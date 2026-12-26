// The Windows launcher on the HLE runtime, through its window and IPC: a game is
// installed, played, stopped, uninstalled and imported from a ZIP, with the
// stand-in for axrb-container (tests/fixtures). A VR game without an OpenXR
// runtime is refused, and so are the backends this build does not have.
import fs from 'node:fs/promises';
import path from 'node:path';
import { execFile } from 'node:child_process';
import { fileURLToPath } from 'node:url';
import { promisify } from 'node:util';
import assert from 'node:assert/strict';
import { HleCli } from '../core/hle.mjs';

const fixture = path.join(path.dirname(fileURLToPath(import.meta.url)), 'fixtures', 'fake-axrb-container.mjs');

export async function libraryActionsSmoke(window, { state, runtime, dialog, persist }) {
  const js = code => window.webContents.executeJavaScript(code);
  const until = async (test, what) => {
    for (let i = 0; i < 200; ++i) {
      if (await test()) return;
      await new Promise(resolve => setTimeout(resolve, 50));
    }
    throw new Error(`Did not happen: ${what}`);
  };
  const shows = code => until(() => js(code), code);
  const buttons = `Array.from(document.querySelectorAll('#details button')).map(b => b.textContent)`;
  const press = text => js(`Array.from(document.querySelectorAll('#details button')).find(b => b.textContent === ${JSON.stringify(text)}).click()`);
  const work = await fs.mkdtemp(path.join(state.directory, 'hle-smoke-'));
  const original = { cli: runtime.hle, message: dialog.showMessageBox, open: dialog.showOpenDialog, inspect: runtime.inspect, downloads: state.data.settings.downloadDir, openXr: process.env.XR_RUNTIME_JSON };
  const identity = { package: 'com.axrb.hleprobe', label: 'HLE probe', version: '1', activity: 'com.axrb.hleprobe.Main', textures: 'exact', codeCache: 'off' };
  const id = `local:${identity.package}`, zipPackage = 'com.axrb.zipprobe';
  const calls = async () => (await fs.readFile(path.join(work, 'calls.log'), 'utf8').catch(() => '')).split('\n').filter(Boolean).map(line => JSON.parse(line).args);
  try {
    // Electron's own program runs the script when it is told to be Node.
    const env = { ...process.env, ELECTRON_RUN_AS_NODE: '1', FAKE_LOG: path.join(work, 'calls.log') };
    runtime.hle = new HleCli({ container: process.execPath, prefix: [fixture], containers: path.join(work, 'containers'), env });
    const originalApk = path.join(work, 'base.apk'), patched = path.join(work, 'base-axrb.apk');
    await fs.writeFile(originalApk, JSON.stringify(identity)); await fs.writeFile(patched, JSON.stringify({ ...identity, label: 'patched' }));
    // A library entry of the older direct mode: patched, its original beside it.
    state.put({ id, package: identity.package, name: identity.label, source: 'local', apk: patched, sourceApk: originalApk, patched: true, installed: false }); await persist();
    // A fresh page: the tests before this one leave a filter in the library.
    window.webContents.reload();
    await new Promise(resolve => window.webContents.once('did-finish-load', resolve));
    await shows(`Boolean(document.querySelector('[data-game="${id}"]'))`);
    await js(`document.querySelector('[data-game="${id}"]').click()`);
    await shows(`${buttons}.includes('Install')`);
    assert.equal(await js(`Boolean(document.querySelector('[data-direct-play]'))`), false);
    for (const expression of ['startAndroid()', 'stopAndroid()', 'setupResume()', `play('${id}', 'android')`, `play('${id}', 'direct')`, `play('${id}', 'quest-bridge')`, 'performanceScan({})']) {
      const result = await js(`window.axrb.${expression}`);
      assert.equal(result.ok, false, expression);
      assert.match(result.error, /disabled in this build|not part of this build|does not measure/, expression);
    }
    await press('Install');
    await shows(`${buttons}.includes('Play')`);
    assert.ok((await calls()).some(args => args.includes('install') && args.includes(originalApk)), 'The original APK is installed, not the patched one');

    // The settings the runtime keeps for this game.
    await shows(`document.querySelector('#game-code-cache')?.checked === false`);
    await js(`document.querySelector('#game-code-cache').click()`);
    await shows(`document.querySelector('#game-code-cache').checked && !document.querySelector('#game-code-cache').disabled`);
    assert.ok((await calls()).some(args => args.join(' ').endsWith(`set ${identity.package} --code-cache on`)));
    for (const values of [`'codeCache', 'yes'`, `'density', '300'`]) assert.match((await js(`window.axrb.gameSettings('${id}', ${values})`)).error, /Unknown game setting/);
    process.env.XR_RUNTIME_JSON = path.join(work, 'no-runtime.json');
    let result = await js(`window.axrb.play('${id}')`);
    assert.equal(result.ok, false);
    assert.match(result.error, /VR game.*OpenXR runtime/);
    await fs.writeFile(process.env.XR_RUNTIME_JSON, JSON.stringify({ runtime: { name: 'Test' } }));
    await press('Play');
    await until(() => runtime.child, 'the game runs');
    await until(async () => (await calls()).some(args => args.includes('run')), 'axrb-container run');
    // Play closed the dialog; open it again for Stop.
    await shows(`!document.querySelector('#details')`);
    await js(`document.querySelector('[data-game="${id}"]').click()`);
    await shows(`${buttons}.includes('Stop')`);
    await shows(`document.querySelector('#game-code-cache')?.disabled`);
    assert.match((await js(`window.axrb.gameSettings('${id}', 'codeCache', 'off')`)).error, /Close the running game/);
    await press('Stop');
    await until(() => !runtime.child, 'the game ended');
    assert.ok((await calls()).some(args => args.includes('stop')));
    assert.equal((await calls()).filter(args => args.includes('install')).length, 1, 'Play does not install an unchanged game again');

    let asked;
    dialog.showMessageBox = async (_window, options) => { asked = options; return { response: 1 }; };
    result = await js(`window.axrb.uninstall('${id}')`);
    assert.equal(result.ok, true, result.error);
    assert.match(asked.detail, /installed game and its saved data/);
    assert.equal(state.data.games.find(g => g.id === id).installed, false);
    await assert.rejects(fs.access(path.join(work, 'containers', identity.package)));

    const archive = path.join(work, 'import.zip');
    await promisify(execFile)('python', ['-c', 'import sys,zipfile; z=zipfile.ZipFile(sys.argv[1],"w"); z.writestr("base.apk","fixture"); z.close()', archive], { windowsHide: true });
    state.data.settings.downloadDir = path.join(work, 'downloads');
    dialog.showOpenDialog = async () => ({ canceled: false, filePaths: [archive] });
    runtime.inspect = async file => ({ id: `local:${zipPackage}`, package: zipPackage, name: 'ZIP probe', activity: `${zipPackage}/.Main`, apk: file, source: 'local', patched: false });
    result = await js('window.axrb.importZip()');
    assert.equal(result.ok, true, result.error);
    const job = () => state.data.jobs.find(j => j.id === result.value);
    await until(() => ['complete', 'failed'].includes(job()?.status), 'the ZIP import');
    assert.equal(job().status, 'complete', job().error);
    assert.equal(job().stage, 'Imported, ready to install');
    assert.equal(state.data.games.find(g => g.package === zipPackage).installed, false);
  } finally {
    await runtime.stop().catch(() => {});
    runtime.hle = original.cli; runtime.inspect = original.inspect; dialog.showMessageBox = original.message; dialog.showOpenDialog = original.open;
    if (original.openXr === undefined) delete process.env.XR_RUNTIME_JSON; else process.env.XR_RUNTIME_JSON = original.openXr;
    state.data.settings.downloadDir = original.downloads;
    state.data.games = state.data.games.filter(game => ![identity.package, zipPackage].includes(game.package));
    await persist();
    await fs.rm(work, { recursive: true, force: true, maxRetries: 5 });
  }
  console.log('HLE actions smoke passed: install, settings, VR check, play, stop, uninstall and ZIP import through axrb-container, and the older backends refused.');
}
