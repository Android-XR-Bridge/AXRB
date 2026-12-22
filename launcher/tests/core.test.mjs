import test from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs/promises';
import os from 'node:os';
import path from 'node:path';
import { createHash } from 'node:crypto';
import { MetaAuth, QuestStore, appId, questApp, post } from '../core/meta.mjs';
import { safeName, allowedDownload, downloadFile } from '../core/download.mjs';
import { State } from '../core/state.mjs';
import { powershellArgs, validPackage } from '../core/runtime.mjs';

test('Quest identifiers and platform validation reject Rift and arbitrary hosts', () => {
  assert.equal(appId('https://www.meta.com/experiences/pinball/7255396864545733/'), '7255396864545733');
  assert.throws(() => appId('https://attacker.test/7255396864545733/'));
  assert.throws(() => appId('https://www.meta.com/experiences/rift/7255396864545733/'));
  assert.equal(questApp({ platform: 'PC' }), false);
  assert.equal(questApp({ platform: 'ANDROID' }), false);
  assert.equal(questApp({ platform: 'ANDROID_6DOF' }), true);
});
test('asset paths reject traversal, Windows devices and alternate data streams', () => {
  for (const name of ['../evil', 'a/b', 'a\\b', 'C:evil', 'CON', 'NUL.png', 'bad.', 'bad ']) assert.throws(() => safeName(name));
  assert.equal(safeName('main.12.com.example.game.obb'), 'main.12.com.example.game.obb');
  assert.throws(() => allowedDownload('https://oculus.com.evil.test/file'));
  assert.throws(() => allowedDownload('http://securecdn.oculus.com/file'));
  assert.throws(() => allowedDownload('https://127.0.0.1/file'));
});
test('SSO callbacks are bound to one challenge and do not expose server token errors', async () => {
  const auth = new MetaAuth(); auth.challenge = 'test-secret'; auth.expires = Date.now() + 5000;
  await assert.rejects(auth.complete('oculus://login?token=0000000000000000&blob=test'), /did not match/);
  let calls = 0;
  auth.request = async () => Response.json(++calls === 1 ? { access_token: 'meta-token' } : { data: { xfr_create_profile_token: { profile_tokens: [{ access_token: 'account-token' }] } } });
  const hash = createHash('sha256').update('test-secret').digest('hex').slice(0,16);
  assert.equal(await auth.complete(`oculus://login?token=${hash}&blob=test`), 'account-token');
  await assert.rejects(auth.complete(`oculus://login?token=${hash}&blob=test`), /expired/);
  await assert.rejects(post('https://test', {}, async () => Response.json({ error: { message: 'OC-SECRET-DO-NOT-LOG', code: 190 } })), e => !e.message.includes('SECRET'));
});
test('a refused Meta request names its step and error codes without the server message', async () => {
  const refuse = body => async () => new Response(body, { status: 400 });
  await assert.rejects(post('https://meta.graph.meta.com/webview_blobs_decrypt', { access_token: 'FRL|x|y', blob: 'b' },
    refuse(JSON.stringify({ error: { message: 'OC-SECRET-DO-NOT-LOG', type: 'OAuthException', code: 100, error_subcode: 33 } }))),
  e => e.message === 'Meta request failed (400, OAuthException code 100 subcode 33) at webview_blobs_decrypt. Try signing in again.');
  await assert.rejects(post('https://meta.graph.meta.com/graphql', { doc_id: '24112177345042346' }, refuse('<html>OC-SECRET-DO-NOT-LOG</html>')),
    e => e.message === 'Meta request failed (400) at graphql 24112177345042346. Try signing in again.');
  await assert.rejects(post('https://meta.graph.meta.com/graphql', {}, refuse(JSON.stringify({ error: { type: 'OC-SECRET token=abc', code: 'x' } }))),
    e => e.message === 'Meta request failed (400) at graphql. Try signing in again.');
});
test('library keeps only Quest entitlements and identifies incomplete results', async () => {
  const api = new QuestStore('test', async () => Response.json({ data: { viewer: { user: { display_name: 'Player', active_entitlements: { nodes: [
    { item: { id: '123456', display_name: 'Quest game', platform: 'ANDROID_6DOF' } },
    { item: { id: '654321', display_name: 'Rift game', platform: 'PC' } }
  ], page_info: { has_next_page: true } } } } } }));
  const result = await api.library(); assert.equal(result.games.length,1); assert.equal(result.games[0].owned,true); assert.equal(result.partial,true);
});
test('Quest download plan includes base APK, OBB and extra assets once', async () => {
  const api = new QuestStore('test', async (_url, options) => {
    const doc = options.body.get('doc_id');
    if (doc === '2885322071572384') return Response.json({ data: { node: { platform: 'ANDROID_6DOF', primary_binaries: { nodes: [{ id: '123456', version_code: 10 }] } } } });
    if (doc === '4734929166632773') return Response.json({ data: { node: { id: '123456', platform: 'ANDROID_6DOF', package_name: 'com.example.game', version_code: 10, size: '1024', obb_binary: { id: '234567', file_name: 'main.obb', size: '2048' }, asset_files: { nodes: [
      { id:'345678', file_name:'extra.pak', size:'512', is_required:true },
      { id:'345678', file_name:'extra.pak', size:'512', is_required:true },
      { id:'456789', file_name:'optional.pak', size:'512', is_required:false }
    ] } } } });
    assert.fail('Unexpected metadata request');
  });
  const plan = await api.plan('999999'); assert.deepEqual(plan.files.map(f => f.kind), ['apk','obb','asset']);
  assert.equal(plan.package,'com.example.game');
  assert.deepEqual(plan.optional, [{ id:'456789', name:'optional.pak', size:512, kind:'asset', type:'optional' }]);
});
test('Quest download plan adds the chosen optional files and refuses unknown ones', async () => {
  const api = new QuestStore('test', async (_url, options) => {
    const doc = options.body.get('doc_id');
    if (doc === '2885322071572384') return Response.json({ data: { node: { platform: 'ANDROID_6DOF', primary_binaries: { nodes: [{ id: '123456', version_code: 10 }] } } } });
    if (doc === '4734929166632773') return Response.json({ data: { node: { id: '123456', platform: 'ANDROID_6DOF', package_name: 'com.example.game', version_code: 10, size: '1024', asset_files: { count: 4, nodes: [
      { id:'345678', file_name:'required.pak', size:'512', is_required:true },
      { id:'456789', file_name:'de.lang', size:'100', is_required:false, asset_file_type:'LANGUAGE_PACK', uri:'https://securecdn.oculus.com/binaries/download/?id=456789' },
      { id:'567890', file_name:'Audio_fr-FR.obb', size:'200', is_required:false, asset_file_type:'DEFAULT' },
      { id:'678901', file_name:'skin.pak', size:'300', is_required:false, iap_item:{ id:'1' } }
    ] } } } });
    assert.fail('Unexpected metadata request');
  });
  const plain = await api.plan('999999');
  assert.deepEqual(plain.files.map(f => f.name), ['base.apk','required.pak']);
  assert.deepEqual(plain.optional.map(f => [f.id, f.type, f.kind]), [['456789','language','asset'],['567890','optional','obb']]);
  assert.equal(plain.optional[0].uri, undefined);
  const chosen = await api.plan('999999', undefined, { optional: ['567890'] });
  assert.deepEqual(chosen.files.map(f => [f.name, f.kind]), [['base.apk','apk'],['required.pak','asset'],['Audio_fr-FR.obb','obb']]);
  assert.equal(chosen.files[2].type, undefined);
  await assert.rejects(api.plan('999999', undefined, { optional: ['678901'] }), /not part of this version/);
});
test('version device tags come per binary and only for the requested app', async () => {
  const tags = { 111111: ['EUREKA', 'FUTURE_DEVICES'], 222222: null };
  const api = new QuestStore('test', async (_url, options) => {
    assert.equal(options.body.get('doc_id'), '24072064135771905');
    const binary = JSON.parse(options.body.get('variables')).binaryID;
    return Response.json({ data: { node: { id: binary, targeted_devices: tags[binary], binary_application: { id: binary === '333333' ? '888888' : '999999' } } } });
  });
  assert.deepEqual(await api.devices('999999', ['111111', '222222']), { 111111: ['EUREKA', 'FUTURE_DEVICES'], 222222: [] });
  await assert.rejects(api.devices('999999', ['333333']), /device information/);
});
test('DLC download availability comes from explicit entitlements', async () => {
  const owned = { id: '222222', display_name: 'Owned', latest_supported_asset_file: { id:'333333', file_name:'extra.pak', size:'20' } };
  const api = new QuestStore('test', async () => Response.json({ data: { node: { active_dlc_entitlements:[{ item: owned }], firstIapItems:{ edges:[{node:owned},{node:{id:'444444',display_name:'Not owned'}}] } } } }));
  const items = await api.dlc('111111'); assert.equal(items.length,2); assert.equal(items[0].owned,true); assert.equal(items[1].owned,false);
});
async function temp(t) { const dir = await fs.mkdtemp(path.join(os.tmpdir(),'axrb-test-')); t.after(() => fs.rm(dir,{recursive:true,force:true})); return dir; }
test('download verifies complete payload and produces a digest', async t => {
  const dir = await temp(t), destination = path.join(dir,'base.apk');
  const result = await downloadFile({ url:'https://securecdn.oculus.com/test', destination, size:4,
    request:async () => new Response('abcd',{headers:{'content-length':'4'}}) });
  assert.equal(await fs.readFile(destination,'utf8'),'abcd'); assert.equal(result.bytes,4);
  assert.equal(result.sha256,createHash('sha256').update('abcd').digest('hex'));
});
test('download trusts streamed bytes when CDN content-length is transformed', async t => {
  const dir = await temp(t), destination = path.join(dir, 'base.apk');
  await downloadFile({ url:'https://securecdn.oculus.com/test', destination, size:4,
    request:async () => new Response('abcd',{headers:{'content-length':'8','content-encoding':'gzip'}}) });
  assert.equal(await fs.readFile(destination, 'utf8'), 'abcd');
});
test('interrupted downloads cannot be marked complete', async t => {
  const dir=await temp(t), destination=path.join(dir,'base.apk');
  await assert.rejects(downloadFile({url:'https://securecdn.oculus.com/test',destination,size:8,request:async()=>new Response('abcd')}),/before the complete/);
  await assert.rejects(fs.access(destination)); assert.equal(await fs.readFile(destination+'.part','utf8'),'abcd');
});
test('resumes only with matching ETag and correct Content-Range', async t => {
  const dir=await temp(t), destination=path.join(dir,'file.obb');
  await fs.writeFile(destination+'.part','ab'); await fs.writeFile(destination+'.part.json',JSON.stringify({size:4,etag:'"v1"'}));
  await downloadFile({url:'https://securecdn.oculus.com/test',destination,size:4,request:async (_url,options)=>{
    assert.equal(options.headers.Range,'bytes=2-'); assert.equal(options.headers['If-Range'],'"v1"');
    return new Response('cd',{status:206,headers:{'content-range':'bytes 2-3/4','content-length':'2',etag:'"v1"'}});
  }}); assert.equal(await fs.readFile(destination,'utf8'),'abcd');
});
test('rejects CDN redirects to local services before issuing the request', async t => {
  const dir=await temp(t);let calls=0;
  await assert.rejects(downloadFile({url:'https://securecdn.oculus.com/test',destination:path.join(dir,'file'),request:async()=>{calls++;return new Response(null,{status:302,headers:{location:'http://localhost:1234'}});}}),/Meta delivery/);
  assert.equal(calls,1);
});
test('library writes serialize and interrupted jobs are recoverable', async t => {
  const dir=await temp(t), state=new State(dir);await state.load();state.put({id:'1',name:'Game'});
  const first=state.save();state.data.jobs.push({id:'job',status:'downloading'});await state.save();await first;
  const reopened=new State(dir);await reopened.load();assert.equal(reopened.data.games[0].name,'Game');assert.equal(reopened.data.jobs[0].status,'interrupted');
});
test('portable copies and moves keep carried files while preserving external paths', async t => {
  const dir = await temp(t), original = path.join(dir, 'AXRB'), copied = path.join(dir, 'AXRB copy'), moved = path.join(dir, 'AXRB moved');
  const apk = path.join(original, 'downloads/game/base.apk'), asset = path.join(original, 'downloads/game/main.obb');
  const external = path.join(dir, 'AXRB-external/game.apk');
  await fs.mkdir(path.dirname(apk), { recursive: true });
  await fs.mkdir(path.dirname(external), { recursive: true });
  await fs.writeFile(apk, 'original APK'); await fs.writeFile(asset, 'expansion data'); await fs.writeFile(external, 'external APK');
  const state = new State(path.join(original, 'data')); await state.load({ portableRoot: original });
  state.data.settings = { managedDirectory: path.join(original, 'AXRB Runtime'), sdk: path.join(original, 'AXRB Runtime/sdk'),
    downloadDir: path.join(original, 'downloads'), ovrportCli: path.join(dir, 'external-tools/ovrport.jar') };
  state.put({ id: 'carried', apk, sourceApk: apk, files: [{ path: asset, kind: 'obb' }], owned: true, installed: true });
  state.put({ id: 'external', apk: external, files: [{ path: external, kind: 'apk' }] });
  await state.save();
  await state.stageRuntime(path.join(original, 'AXRB Runtime'), new Set(['com.game.carried']));
  const originalLibrary = await fs.readFile(path.join(original, 'data/library.json'), 'utf8');
  await fs.cp(original, copied, { recursive: true });
  await fs.writeFile(path.join(copied, 'downloads/game/base.apk'), 'copied APK');

  const copy = new State(path.join(copied, 'data')); await copy.load({ portableRoot: copied });
  assert.equal(await fs.readFile(copy.data.games[0].apk, 'utf8'), 'copied APK', 'a copy must not keep using the still-existing original');
  assert.equal(await fs.readFile(copy.data.games[0].files[0].path, 'utf8'), 'expansion data');
  assert.equal(copy.data.games[0].sourceApk, copy.data.games[0].apk, 'the pre-patch original follows the copy too');
  assert.deepEqual(copy.data.settings, { ...state.data.settings, managedDirectory: path.join(copied, 'AXRB Runtime'),
    sdk: path.join(copied, 'AXRB Runtime/sdk'), downloadDir: path.join(copied, 'downloads') });
  assert.equal(copy.data.games[1].apk, external, 'a sibling with the same prefix is not inside the portable root');
  assert.equal(copy.data.games[1].files[0].path, external);
  assert.equal(copy.data.games[0].owned, true); assert.equal(copy.data.games[0].installed, true);
  assert.deepEqual(await copy.pendingRuntime(), { directory: path.join(copied, 'AXRB Runtime'), installed: ['com.game.carried'] });
  assert.equal(await fs.readFile(path.join(original, 'data/library.json'), 'utf8'), originalLibrary);

  // Explicitly moving runtime/download storage outside the portable folder is
  // respected on the next move; carried APK records still follow their files.
  copy.data.settings.managedDirectory = path.join(dir, 'external-runtime');
  copy.data.settings.sdk = path.join(dir, 'external-runtime/sdk');
  copy.data.settings.downloadDir = path.join(dir, 'external-downloads');
  await copy.save(); await fs.rename(copied, moved);
  const reopened = new State(path.join(moved, 'data')); await reopened.load({ portableRoot: moved });
  assert.equal(await fs.readFile(reopened.data.games[0].apk, 'utf8'), 'copied APK');
  assert.equal((await reopened.pendingRuntime()).directory, path.join(moved, 'AXRB Runtime'));
  assert.deepEqual(reopened.data.settings, copy.data.settings);
  const restarted = new State(path.join(moved, 'data')); await restarted.load({ portableRoot: moved });
  assert.deepEqual(restarted.data, reopened.data, 'the migrated paths survive restart without being rebased twice');
  const installedMode = new State(path.join(original, 'data')); await installedMode.load();
  assert.equal(await fs.readFile(installedMode.data.games[0].apk, 'utf8'), 'original APK');
});
test('PowerShell paths and game names are literal, including quotes and substitutions', () => {
  const args=powershellArgs('C:\\project\\run.ps1',{GameName:"A 'quote' $(Get-Content secret)",GpuSharing:true,FpsHud:false});
  // -File puts each value in its own argv entry, so it reaches the parameter
  // binder unquoted and unexpanded. A false switch is absent, not "-Flag:$false".
  assert.deepEqual(args,['-NoProfile','-NonInteractive','-OutputFormat','Text','-ExecutionPolicy','Bypass',
    '-File','C:\\project\\run.ps1','-GameName',"A 'quote' $(Get-Content secret)",'-GpuSharing']);
  assert.ok(!args.includes('-EncodedCommand'));
  assert.throws(()=>powershellArgs('C:\\project\\run.ps1',{GameName:'-Sdk'}),/cannot start with/);
  assert.throws(()=>powershellArgs('C:\\project\\run.ps1',{'Bad Key':'x'}),/Invalid PowerShell parameter/);
  assert.throws(()=>validPackage('com.game;rm'));assert.equal(validPackage('com.example.game'),'com.example.game');
});
