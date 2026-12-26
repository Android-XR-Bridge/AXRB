import test from 'node:test';
import assert from 'node:assert/strict';
import {EventEmitter} from 'node:events';
import {createRequire} from 'node:module';
import {createHash} from 'node:crypto';
import fs from 'node:fs/promises';
import os from 'node:os';
import path from 'node:path';
import {LauncherUpdates,updateBlocker,updatesItself} from '../core/updates.mjs';
import {outsideProgram} from '../core/portable.mjs';
import {checkedFolders} from '../core/setup-folders.mjs';
import {HleRuntime} from '../core/hle.mjs';
const require=createRequire(import.meta.url);
async function folder(t) {
 const directory=await fs.mkdtemp(path.join(os.tmpdir(),'axrb-updates-'));
 t.after(()=>fs.rm(directory,{recursive:true,force:true,maxRetries:5}));
 return directory;
}
function fixture({choice=0,fail=false,blockers=[],answers=[]}={}) {
 const calls=[];const updater=new EventEmitter();
 updater.checkForUpdates=async()=>calls.push('check');
 updater.downloadUpdate=async()=>{calls.push('download');if(fail)throw new Error('Checksum mismatch');};
 updater.quitAndInstall=(...args)=>calls.push(['install',...args]);
 const prompts=[];
 const updates=new LauncherUpdates({updater,prompt:async options=>{prompts.push(options);return {response:answers.shift()??choice};},install:async()=>{calls.push('close');updates.finishInstall();},blocker:async()=>blockers.shift()??'',progress:value=>calls.push(['progress',value])});
 return {updates,updater,calls,prompts};
}
test('startup check runs once; no download or implicit installation',async()=>{
 const f=fixture();await f.updates.check();await f.updates.check();assert.deepEqual(f.calls,['check']);
 assert.equal(f.updater.autoDownload,false);assert.equal(f.updater.autoInstallOnAppQuit,false);assert.equal(f.updater.allowDowngrade,false);
});
test('Later leaves installation untouched',async()=>{const f=fixture({choice:1});await f.updates.offer({version:'2.0.0'});assert.deepEqual(f.calls,[]);});
test('approved update downloads before shutdown and installation',async()=>{
 const f=fixture();await f.updates.offer({version:'2.0.0'});
 assert.deepEqual(f.calls,[['progress',0],'download',['progress',-1],'close',['install',false,true]]);
});
test('verification errors cannot reach installer',async()=>{
 const f=fixture({fail:true});await f.updates.offer({version:'2.0.0'});assert.equal(f.updates.ready,false);
 assert.equal(f.prompts.at(-1).type,'error');assert.ok(!f.calls.includes('close'));assert.throws(()=>f.updates.finishInstall(),/verified/);
});
test('a running game or task holds the update back until the player asks again',async()=>{
 const later=fixture({blockers:['A game is still running.'],answers:[0,1]});await later.updates.offer({version:'3.0.1'});
 assert.equal(later.updates.ready,true);assert.ok(!later.calls.includes('close'));
 assert.match(later.prompts.at(-1).detail,/A game is still running[\s\S]*next time/);
 const again=fixture({blockers:['A game is still running.','A game is still running.']});await again.updates.offer({version:'3.0.1'});
 assert.equal(again.prompts.length,3);assert.deepEqual(again.calls.slice(-2),['close',['install',false,true]]);
});
test('an update waits for tasks and games, and for folders it would delete',async t=>{
 const appFolder=path.join(await folder(t),'AXRB'),data=path.join(appFolder,'AXRB-Emulatorless Runtime');
 await fs.mkdir(data,{recursive:true});
 const outside=path.join(path.dirname(appFolder),'data'),idle={child:null,running:async()=>[]};
 const blocker=values=>updateBlocker({busy:false,runtime:idle,appFolder,folders:[outside,undefined],...values});
 assert.equal(await blocker(),'');
 assert.match(await blocker({busy:true}),/still working/);
 assert.match(await blocker({runtime:{...idle,child:{},game:'local:a.b'}}),/game is still running/);
 assert.match(await blocker({runtime:{...idle,running:async()=>['a.b']}}),/game is still running/);
 const cli={list:async()=>[{package:'a.b',running:false},{package:'c.d',running:true}]};
 assert.deepEqual(await new HleRuntime('root',{},()=>{},{cli,resources:{}}).running(),['c.d']);
 // An installation with missing files cannot answer; the update repairs it.
 assert.equal(await blocker({runtime:{...idle,running:async()=>{throw new Error('ENOENT');}}}),'');
 assert.ok((await blocker({folders:[outside,data]})).includes(data));
 assert.equal(await blocker({folders:[path.join(path.parse(appFolder).root,'not-there','data')]}),'');
});
test('games and downloads cannot be put into the folder that an update replaces',async t=>{
 const programRoot=path.join(await folder(t),'AXRB');await fs.mkdir(programRoot);
 const beside=path.join(path.dirname(programRoot),'AXRB data'),setup={directory:beside,status:{},programRoot};
 assert.equal(outsideProgram(programRoot,beside),beside);assert.equal(outsideProgram('',programRoot),programRoot);
 assert.throws(()=>checkedFolders(setup,{directory:programRoot}),/outside the AXRB program folder/);
 assert.throws(()=>checkedFolders(setup,{directory:beside,downloadDirectory:path.join(programRoot,'downloads')}),/outside the AXRB program folder/);
 assert.equal(checkedFolders(setup,{directory:beside}).downloads,undefined);
});
test('only the launcher that the Windows setup installed updates itself',async t=>{
 const resources=await folder(t),installed={platform:'win32',packaged:true,env:{},resources};
 assert.equal(updatesItself(installed),false);
 await fs.writeFile(path.join(resources,'app-update.yml'),'provider: github\n');
 assert.equal(updatesItself(installed),true);
 for(const other of [{platform:'darwin'},{platform:'linux'},{packaged:false},{smoke:true},{portable:resources},{env:{PORTABLE_EXECUTABLE_FILE:'x'}},{enabled:false}])
  assert.equal(updatesItself({...installed,...other}),false,JSON.stringify(other));
});
test('the update channel is this project and reaches no other build',()=>{
 const {build}=require('../package.json');
 assert.deepEqual(build.win.publish,{provider:'github',owner:'Android-XR-Bridge',repo:'AXRB'});
 assert.equal(build.publish,null);
 for(const system of ['linux','macos','frame']) {
  const config=require(`../electron-builder.${system}.cjs`);
  assert.equal(config.publish,null,system);assert.equal(config.win,undefined,system);
  for(const target of ['linux','mac','deb','appImage'])assert.equal(config[target]?.publish,undefined,`${system} ${target}`);
 }
});
test('latest.yml has to match the setup beside it',async t=>{
 const {verifyUpdateFeed}=require('../verify-update-feed.cjs'),directory=await folder(t),name='AXRB-Emulatorless-Setup-3.0.1.exe';
 const setup=Buffer.from('setup'),sha512=createHash('sha512').update(setup).digest('base64');
 const feed=(values={})=>{const v={version:'3.0.1',name,sha512,size:setup.length,...values};
  return fs.writeFile(path.join(directory,'latest.yml'),`version: ${v.version}\nfiles:\n  - url: ${v.name}\n    sha512: ${v.sha512}\n    size: ${v.size}\npath: ${v.name}\nsha512: ${v.sha512}\nreleaseDate: '2027-01-01T00:00:00.000Z'\n`);};
 await fs.writeFile(path.join(directory,name),setup);await feed();
 await assert.rejects(verifyUpdateFeed(directory,'3.0.1'),/blockmap/);
 await fs.writeFile(path.join(directory,`${name}.blockmap`),'x');
 assert.match(await verifyUpdateFeed(directory,'3.0.1'),/5 bytes/);
 await assert.rejects(verifyUpdateFeed(directory,'3.0.2'),/offers version 3\.0\.1/);
 for(const [wrong,error] of [[{name:'AXRB-Setup-3.0.1.exe'},/other files/],[{sha512:createHash('sha512').update('x').digest('base64')},/checksum/],[{size:6},/size/]]) {
  await feed(wrong);await assert.rejects(verifyUpdateFeed(directory,'3.0.1'),error);
 }
});
test('duplicate available events share one offer',async()=>{
 const f=fixture();await Promise.all([f.updates.offer({version:'2.0.0'}),f.updates.offer({version:'2.0.0'})]);assert.equal(f.prompts.length,1);
});
