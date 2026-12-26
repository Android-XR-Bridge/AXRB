// Which build updates itself, and when an update may be installed.
import { existsSync } from 'node:fs';
import path from 'node:path';
import { buildProfile } from './build-profile.mjs';
import { insideFolder } from './portable.mjs';

// Only the launcher that the Windows setup installed. electron-builder writes
// app-update.yml into no other build (package.json, build.win.publish), and
// copies that run without an installation never ask for updates either.
export function updatesItself({ platform = process.platform, packaged, smoke = false, portable = '', env = process.env, resources, enabled = buildProfile.updatesEnabled }) {
  return Boolean(enabled && platform === 'win32' && packaged && !smoke && !portable && !env.PORTABLE_EXECUTABLE_FILE && existsSync(path.join(resources, 'app-update.yml')));
}

// Why an update cannot be installed now, '' if it can. The installer ends every
// program that runs from AXRB's folder, a game too, and then replaces that
// folder with everything in it.
export async function updateBlocker({ busy, runtime, appFolder, folders = [] }) {
  if (busy) return 'AXRB is still working on something. Wait until it is done, or cancel it.';
  // A game that an earlier launcher left running counts as well.
  // One that cannot be asked about has lost files, which the update brings back.
  const games = runtime.child ? [runtime.game] : await Promise.resolve(runtime.running?.() ?? []).catch(() => []);
  if (games.length) return 'A game is still running. Save your progress and close it first.';
  // A folder on a drive that is not there now is not in AXRB's folder.
  const inside = folder => { try { return insideFolder(appFolder, folder); } catch { return false; } };
  const lost = folders.find(folder => folder && inside(folder));
  return lost ? `The folder ${lost} is inside the folder of the AXRB program, so the update would delete it. Move it to another place first.` : '';
}

// Electron-updater owns version comparison, checksum/signature verification and
// NSIS installation. Keep prompts and AXRB shutdown separate for testing.
export class LauncherUpdates {
  constructor({updater, prompt, install, progress=()=>{}, log=()=>{}, blocker=()=>''}) {
    Object.assign(this,{updater,prompt,install,progress,log,blocker});
    this.pending=false; this.ready=false; this.started=false;
    updater.autoDownload=false;
    updater.autoInstallOnAppQuit=false;
    updater.allowPrerelease=false;
    updater.allowDowngrade=false;
    updater.on('error',error=>log(`Update: ${error.message}`));
    updater.on('download-progress',value=>progress(Math.min(1,Math.max(0,value.percent/100))));
    updater.on('update-available',info=>{void this.offer(info);});
  }
  async check() {
    if(this.started)return;
    this.started=true;
    try {await this.updater.checkForUpdates();} catch(error){this.log(`Update check: ${error.message}`);}
  }
  async offer(info) {
    if(this.pending)return;
    this.pending=true;
    try {
      const choice=await this.prompt({type:'question',title:'AXRB update',message:`AXRB ${info.version} is available.`,detail:'Download and install the update? Your games, saves and settings are kept.',buttons:['Download and install','Later'],defaultId:0,cancelId:1,noLink:true});
      if(choice.response!==0)return;
      this.progress(0);
      await this.updater.downloadUpdate();
      this.ready=true;this.progress(-1);
      for(let reason;(reason=await this.blocker());) {
        const answer=await this.prompt({type:'info',title:'AXRB update ready',message:'The update is downloaded.',detail:`${reason}\n\nIf you choose Later, AXRB offers the update again the next time you start it.`,buttons:['Install now','Later'],defaultId:0,cancelId:1,noLink:true});
        if(answer.response!==0)return;
      }
      await this.install();
    } catch(error) {
      this.progress(-1);this.log(`Update failed: ${error.message}`);
      await this.prompt({type:'error',title:'AXRB update failed',message:'AXRB could not install the update.',detail:String(error.message).slice(0,1200),buttons:['OK']});
    } finally {this.pending=false;}
  }
  finishInstall() {if(!this.ready)throw new Error('No verified update is ready.');this.updater.quitAndInstall(false,true);}
}
