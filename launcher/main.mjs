import { app, BrowserWindow, ipcMain, dialog, shell, safeStorage, session, clipboard, nativeImage } from 'electron';
import fs from 'node:fs/promises';
import { existsSync } from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { randomUUID, createHash } from 'node:crypto';
import { MetaAuth, QuestStore, appId, nodes } from './core/meta.mjs';
import { downloadFile, safeName, checkSpace } from './core/download.mjs';
import { State } from './core/state.mjs';
import { Runtime, run } from './core/runtime.mjs';
import { prepareBridge } from './core/quest-bridge.mjs';
import { checkDirectRuntime, directLaunchFiles, directPaths, directSystemReady, ensureDirectSystem, seedExternalStorage, writeAssetList } from './core/direct.mjs';
import { buildProfile, checkBackendRequest, requireEmulator, windowsUsesHle } from './core/build-profile.mjs';
import { DirectSetup } from './core/direct-setup.mjs';
import { Setup, identifyArchives, avdDirectory, parseStorageGB, planStorageChange, withStorageGB } from './core/setup.mjs';
import { loadLibraryArtwork } from './core/artwork.mjs';
import { Quest, ensurePlatformTools } from './core/quest.mjs';
import { classifyAsset, fileRecord, findCompanionAssets, findOriginalApk, importGameArchive } from './core/game-files.mjs';
import { exportGamesZip, gameExportFilename } from './core/game-export.mjs';
import { collectDiagnostics, describeSessionEnd, parseSessionRecord, redact, uploadDiagnostics } from './core/diagnostics.mjs';
import { LiveDiagnostics } from './core/live-diagnostics.mjs';
import { EmulatorWatchdog } from './core/watchdog.mjs';
import { createCloseRequest } from './core/close-request.mjs';
import { migrateClockPolicy } from './core/clock-policy.mjs';
import { loadCompatibilityProfiles, resolveCompatibility, compatibilityPatchArgs, compatibilityRuntimeOptions } from './core/compatibility.mjs';
import { Ovrport, selectedPatchArgs } from './core/ovrport.mjs';
import { MetaSession } from './core/session.mjs';
import { carryPortableFiles, configurePortable, outsideProgram, portableOutput, removeManagedImportFiles, sweepPortableTemp } from './core/portable.mjs';
import { performanceScanArgs, performanceScanTimeout } from './core/performance.mjs';
import { ChatGPTAuth } from './core/chatgpt-auth.mjs';
import { AiDiagnostics, cleanEvidence, checkedText, MAX_EVIDENCE } from './core/ai-diagnostics.mjs';
import { DiagnosticHarness } from './core/ai-tools.mjs';
import electronUpdater from 'electron-updater';
import { LauncherUpdates, updateBlocker, updatesItself } from './core/updates.mjs';
import { measureDirectoryBytes, parseAndroidDataUsage } from './core/storage-info.mjs';
import { Debloat } from './core/debloat.mjs';
import { frameHost, icoPngImages, linuxHost, localDataDirectory, macHost, waydroidHost } from './core/platform.mjs';
import { HleCli, HleRuntime, HleSetup, OPENXR_HELP, findOpenXr, hleResources, rincastListening } from './core/hle.mjs';
import { FrameRuntime, FrameSetup, FrameSteam, frameResources, withLauncherEntry } from './core/frame.mjs';
import { WaydroidCli, WaydroidRuntime, checkResources, linuxResources, resourceProblem } from './core/waydroid.mjs';
import { WaydroidSetup } from './core/waydroid-setup.mjs';

// Keep the packaged app in Electron GUI mode even when launched from a shell
// that uses ELECTRON_RUN_AS_NODE for other tooling.
delete process.env.ELECTRON_RUN_AS_NODE;
const directory = path.dirname(fileURLToPath(import.meta.url)), root = app.isPackaged ? path.join(process.resourcesPath, 'runtime') : path.dirname(directory);
if (app.isPackaged) process.env.PATH = path.join(root, 'tools/python') + path.delimiter + process.env.PATH;
// Helper scripts report paths and APK labels as JSON on stdout. A host locale
// such as cp1252 cannot encode every path AXRB may be extracted to, so pin all
// Python children to UTF-8 instead of inheriting the machine's code page.
process.env.PYTHONUTF8 = '1';
const smoke = process.argv.includes('--smoke-test');
const debug = process.argv.includes('--axrb-debug') || process.argv.includes('--debug') || process.env.AXRB_DEBUG === '1';
app.setName(buildProfile.productName);
// Linux and the Steam Frame share the Unix conventions (PNG icon, XDG paths).
// macOS shares them too, and runs games in the HLE runtime (core/hle.mjs).
const unixHost = linuxHost || frameHost || macHost;
// Windows runs games in the HLE runtime too, unless the build brings back an
// older backend (core/build-profile.mjs).
const windowsHle = !unixHost && windowsUsesHle(), hleHost = macHost || windowsHle;
if (!unixHost) app.setAppUserModelId('org.axrb.emulatorless');
const profile = app.commandLine.getSwitchValue('user-data-dir');
const portable = app.isPackaged && existsSync(path.join(path.dirname(process.execPath), 'AXRB-Emulatorless.portable')) ? path.dirname(process.execPath) : '';
// Where the setup installed the launcher. Updates replace that folder.
const programRoot = app.isPackaged && !unixHost && !portable ? path.dirname(process.execPath) : '';
if (portable) configurePortable(app, portable);
else if (profile) app.setPath('userData', path.resolve(profile));
else if (smoke) app.setPath('userData', path.join(root, 'out/launcher/smoke'));
else app.setPath('userData', path.join(app.getPath('appData'), buildProfile.productName));
if (!app.requestSingleInstanceLock()) app.quit();
app.on('second-instance', () => { window?.show(); window?.focus(); });
let window, authWindow, state, runtime, token = '', account = '', busy = false;
let setup;
let launcherUpdates, installUpdateOnQuit = false;
let metaSession;
let liveDiagnostics, reviewedDiagnostics = null;
let emulatorWatchdog;
let chatgpt, aiDiagnostics;
// Structured per-game-session records (newest first) shipped in every
// diagnostics bundle; the run script also writes logs/game/session.json.
const sessionRecords = [];
const sessionRecordPath = () => path.join(process.env.AXRB_DATA_HOME || path.join(root, 'out'), 'logs/game/session.json');
let quitting = false;
// Linux runs games in Waydroid (docs/linux_waydroid.md). localData is
// %LOCALAPPDATA% on Windows and the XDG data home on Linux.
const localData = localDataDirectory();
const linuxFiles = waydroidHost ? linuxResources({ packaged: app.isPackaged, resourcesPath: process.resourcesPath, root }) : null;
let waydroidCli;
// Steam Frame (docs/steam_frame.md): games run in Lepton, installed as Steam shortcuts.
const frameFiles = frameHost ? frameResources({ packaged: app.isPackaged, resourcesPath: process.resourcesPath, root }) : null;
// macOS (docs/macos_build.md) and Windows: the HLE build, axrb-container and its containers.
const hleFiles = hleHost ? hleResources({ packaged: app.isPackaged, resourcesPath: process.resourcesPath, root,
  runtimeDirectory: () => setup?.directory || state?.data.settings.managedDirectory || path.join(portable || localData, buildProfile.runtimeDirectory) }) : null;
let compatibilityProfiles;
const ovrport = new Ovrport(run, frameHost ? { java: frameResources({ packaged: app.isPackaged, resourcesPath: process.resourcesPath, root }).java } : {});
// Quitting must not leave a half-copied portable import behind; aborting lets
// carryPortableFiles remove its partial directory before the process goes away.
const shutdown = new AbortController();
app.on('before-quit', event => {
  if (quitting) return;
  event.preventDefault();
  void requestClose();
});
const requestClose = createCloseRequest({
  getStatus: () => !buildProfile.emulatorEnabled ? Promise.resolve({ running: Boolean(runtime?.child) }) : runtime ? runtime.status() : Promise.resolve({ running: false }),
  prompt: async () => {
    if (installUpdateOnQuit) {
      const {response}=await dialog.showMessageBox(window,{type:'question',title:'Install AXRB update?',message:`Stop the ${buildProfile.emulatorEnabled?'emulator':'game'} and install the update?`,detail:'The running game will close. Save your progress first.',buttons:[`Stop ${buildProfile.emulatorEnabled?'emulator':'game'} and install`,'Later'],defaultId:1,cancelId:1,noLink:true});
      return response===0?'stop':'cancel';
    }
    const { response } = await dialog.showMessageBox(window, {
      type: 'question', title: 'Close AXRB?',
      message: buildProfile.emulatorEnabled ? 'The Android emulator is still running.' : 'A game is still running.',
      detail: buildProfile.emulatorEnabled ? 'Stop the emulator before closing? Any running game will also be stopped.' : 'Save your progress before closing the game.',
      buttons: [buildProfile.emulatorEnabled ? 'Stop emulator and close' : 'Stop game and close', 'Leave running and close', 'Cancel'],
      defaultId: 0, cancelId: 2, noLink: true,
    });
    return ['stop', 'leave', 'cancel'][response];
  },
  stop: () => exclusive(async () => {
    if (setup?.status?.active) throw new Error('Wait for runtime setup to finish before stopping the emulator.');
    if (buildProfile.emulatorEnabled) await runtime.stopEmulator(); else await runtime.stop();
  }),
  onError: async error => {
    liveDiagnostics?.append('launcher', `Close cancelled: ${message(error)}`, { tag: 'runtime', level: 'E' });
    await dialog.showMessageBox(window, { type: 'error', title: 'AXRB is still open',
      message: 'Could not finish closing the launcher.', detail: message(error) });
  },
  quit: async () => {
    if (installUpdateOnQuit && (busy || setup?.status?.active || aiDiagnostics?.controller)) throw new Error('Finish the current operation before installing the update.');
    quitting = true;
    shutdown.abort();
    chatgpt?.cancel(); aiDiagnostics?.cancel();
    try {
      if (!liveDiagnostics) return;
      // Waiting for the watchdog's poll in flight, then running another, could
      // hold quit for 20 seconds. Its last reading is at most a poll old, and
      // anything AXRB itself is still starting keeps the server.
      const watched = emulatorWatchdog?.snapshot().phase;
      emulatorWatchdog?.stop();
      if (runtime.bridgeStopEvent) await runtime.stop().catch(error => liveDiagnostics.append('launcher', `Quest Bridge shutdown failed: ${message(error)}`, { tag: 'runtime', level: 'E' }));
      const idle = !busy && !setup?.status?.active && await runtime.adbServerIdle(watched).catch(() => false);
      if (buildProfile.emulatorEnabled) liveDiagnostics.append('launcher', idle ? 'Stopping the ADB server; Android is not running.' : 'Leaving the ADB server running for Android or a game session.', { tag: 'runtime' });
      // Capture stops first so its logcat children end quietly with the launcher.
      await liveDiagnostics.stop();
      if (idle) await runtime.stopAdbServer();
    } finally {
      if (installUpdateOnQuit) launcherUpdates.finishInstall();
      else app.quit();
    }
  },
});
const controllers = new Map();
const searchResults = new Map();
let artworkTask;
function refreshArtwork() {
  if (artworkTask) return artworkTask;
  artworkTask = loadLibraryArtwork(state.data.games, new QuestStore(), async (id, artwork) => {
    const game = state.data.games.find(g => g.id === id);
    if (game) { Object.assign(game, artwork); await persist(); }
  }).finally(() => { artworkTask = null; });
  return artworkTask;
}
const uiPath = path.join(directory, 'dist/index.html');
const message = error => String(error?.message || error).replace(/(?:OC|FRL|EA)[A-Za-z0-9_|-]{30,}/g, '[redacted]').replace(/access_token=[^\s&]+/g, 'access_token=[redacted]');
const exists = async file => { try { await fs.access(file); return true; } catch { return false; } };
function publicState() {
  return { ...state.data, build: buildProfile, setup: setup?.status, signedIn: Boolean(token), account, running: runtime.game, busy, portable: Boolean(portable),
    ...(waydroidHost ? { platform: 'linux' } : frameHost ? { platform: 'frame' } : macHost ? { platform: 'macos' } : windowsHle ? { platform: 'windows' } : {}),
    emulator: emulatorWatchdog?.snapshot() ?? null,
    // Credentials and signed CDN URLs never reach the renderer or library file.
    games: state.data.games.map(g => {
      const resolution = resolveCompatibility(compatibilityProfiles, g);
      const { status, label, summary, verifiedVersions } = resolution;
      // Direct mode runs the store APK when its profile provides the legacy Oculus driver.
      const directUnpatched = compatibilityRuntimeOptions(resolution).legacyOculusDriver === true;
      return { ...g, compatibility: { status, label, summary, verifiedVersions, directUnpatched },
        files: g.files?.map(f => ({ name: f.name, path: f.path, kind: f.kind, size: f.size })) };
    }) };
}
function changed() { if (window && !window.isDestroyed()) window.webContents.send('axrb:changed', publicState()); }
async function persist() { await state.save(); changed(); }
function getGame(id) { const game = state.data.games.find(g => g.id === id); if (!game) throw new Error('Game is no longer in your library.'); return game; }
function store() { if (!token) throw new Error('Sign in to Meta first.'); return new QuestStore(token); }
async function configuredCli() {
  const cli = state.data.settings.ovrportCli;
  if (!cli || !await exists(cli)) throw new Error('Choose the ovrport CLI executable or JAR in Settings first.');
  return portableOutput(portable, cli);
}
function handler(name, callback) {
  ipcMain.handle(`axrb:${name}`, async (event, ...args) => {
    if (event.sender !== window.webContents || event.senderFrame !== window.webContents.mainFrame) throw new Error('Untrusted launcher request.');
    const started = Date.now(), trace = !name.startsWith('ai') && !['state', 'diagnosticsRead', 'diagnostics', 'copyText'].includes(name);
    if (trace) liveDiagnostics?.append('launcher', `${name} started`, { tag: 'operation' });
    try {
      checkBackendRequest(name, args, buildProfile.emulatorEnabled, { waydroid: waydroidHost, frame: frameHost, hle: hleHost, windows: windowsHle });
      if (name === 'play' && !args[1] && !buildProfile.emulatorEnabled) args[1] = frameHost ? 'frame' : waydroidHost ? 'waydroid' : hleHost ? 'hle' : 'direct';
      // A player who skipped the emulator's setup plays in direct mode only.
      if (setup?.status.directOnly && (['install', 'uninstall', 'startAndroid', 'stopAndroid', 'permissions', 'setPermission', 'storage'].includes(name) || (name === 'play' && args[1] !== 'direct'))) {
        throw new Error('The Android emulator is not set up. Play in direct mode, or set up the emulator in Settings.');
      }
      if (setup && setup.status.phase !== 'ready' && ['play', 'install', 'uninstall', 'removeImported', 'import', 'patch', 'settings', 'questDevices', 'questGames', 'questImport', 'importZip', 'startAndroid', 'stopAndroid'].includes(name)) throw new Error('Complete runtime setup first.');
      const value = await callback(...args);
      if (trace) liveDiagnostics?.append('launcher', `${name} completed (${Date.now() - started} ms)`, { tag: 'operation' });
      return { ok: true, value };
    } catch (error) {
      const text = message(error);
      if (trace) liveDiagnostics?.append('launcher', `${name} failed: ${text}`, { level: 'E', tag: 'operation' });
      // A message rewritten for the player keeps the tool's original text as
      // its cause; diagnostics carry both so nothing the tool said is lost.
      if (trace && error?.cause) liveDiagnostics?.append('launcher', `${name} failure detail: ${message(error.cause)}`, { level: 'E', tag: 'operation' });
      return { ok: false, error: text };
    }
  });
}
async function listAdbProcesses() {
  if (process.platform !== 'win32') return null;
  try {
    const output = await run('powershell.exe', ['-NoProfile', '-NonInteractive', '-Command',
      "Get-CimInstance Win32_Process -Filter \"Name='adb.exe'\" | ForEach-Object { \"$($_.ProcessId) $($_.ExecutablePath) $($_.CommandLine)\" }"], { timeout: 10000 });
    return output.trim() || '(no adb.exe processes)';
  } catch (error) { return `(unavailable: ${message(error)})`; }
}
async function exclusive(callback) { if (busy) throw new Error('Wait for the current install or patch to finish.'); busy = true; changed(); try { return await callback(); } finally { busy = false; changed(); } }

async function syncInstalled() {
  if (busy) return false;
  const installed = await runtime.installed();
  if (!installed || busy) return false;
  state.data.games = state.data.games.filter(g => !(g.source === 'installed' && g.package?.startsWith('com.axrb.')));
  for (const game of state.data.games) game.installed = Boolean(game.package && installed.has(game.package));
  for (const pkg of installed) {
    if (pkg.startsWith('com.axrb.') || pkg.startsWith('com.google.') || state.data.games.some(g => g.package === pkg)) continue;
    try {
      const game = await runtime.importInstalled(pkg, path.join(state.directory, 'icons', `${pkg}.png`));
      if (game) state.put(game);
    } catch { /* Non-launchable packages remain outside the games library. */ }
  }
  await persist(); return true;
}
async function syncMeta() {
  const result = await store().library();
  for (const game of state.data.games) if (game.source === 'meta') game.owned = false;
  for (const game of result.games) state.put(game);
  account = result.name; await persist();
  refreshArtwork().catch(() => {});
  return { partial: result.partial, count: result.games.length };
}
async function login() {
  if (authWindow && !authWindow.isDestroyed()) { authWindow.focus(); return; }
  const auth = new MetaAuth();
  const url = await auth.begin();
  return new Promise((resolve, reject) => {
    const partition = `axrb-meta-${randomUUID()}`;
    const authSession = session.fromPartition(partition);
    authSession.setPermissionRequestHandler((_wc, _permission, callback) => callback(false));
    authWindow = new BrowserWindow({ width: 560, height: 800, title: 'Sign in to Meta', parent: window,
      autoHideMenuBar: true, webPreferences: { partition, sandbox: true, contextIsolation: true, nodeIntegration: false } });
    let completed = false, processing = false;
    const navigate = async (event, target) => {
      let dest; try { dest = new URL(target); } catch { event?.preventDefault(); return; }
      if (['oculus:', 'oculus-client:'].includes(dest.protocol)) {
        event?.preventDefault(); if (processing) return; processing = true;
        try {
          const value = await auth.complete(target);
          await metaSession.save(value);
          token = value; completed = true; authWindow.close(); changed(); resolve();
        } catch (error) { completed = true; authWindow.close(); reject(error); }
      } else if (dest.protocol !== 'https:' || !['meta.com', 'facebook.com', 'oculus.com', 'instagram.com'].some(d => dest.hostname === d || dest.hostname.endsWith(`.${d}`))) event?.preventDefault();
    };
    authWindow.webContents.on('will-navigate', navigate);
    authWindow.webContents.on('will-redirect', navigate);
    authWindow.webContents.setWindowOpenHandler(({ url: target }) => { navigate({ preventDefault() {} }, target); const u = new URL(target); if (u.protocol === 'https:' && ['meta.com', 'facebook.com', 'oculus.com', 'instagram.com'].some(d => u.hostname === d || u.hostname.endsWith(`.${d}`))) authWindow?.loadURL(target); return { action: 'deny' }; });
    authWindow.on('closed', () => { authWindow = null; if (!completed) reject(new Error('Sign-in was cancelled.')); });
    authWindow.loadURL(url).catch(() => { if (!completed) { completed = true; authWindow?.close(); reject(new Error('Could not load Meta sign-in.')); } });
  });
}

function optionalFiles(value) {
  if (value === undefined || value === null) return [];
  if (!Array.isArray(value) || value.length > 500 || !value.every(id => typeof id === 'string' && /^\d{1,30}$/.test(id))) throw new Error('Invalid optional file selection.');
  return [...new Set(value)];
}

async function downloadGame(id, binaryId, dlcId, optional = []) {
  if (busy) throw new Error('Wait for the current import or installation to finish.');
  const game = getGame(id);
  if (state.data.jobs.some(j => j.gameId === id && ['queued', 'downloading', 'installing', 'patching'].includes(j.status))) throw new Error('This game already has an active task.');
  const api = store();
  const job = { id: randomUUID(), gameId: id, name: game.name, status: 'queued', completed: 0, total: 0, binaryId, dlcId, ...(optional.length ? { optional } : {}), stage: 'Checking Quest build' };
  state.data.jobs.unshift(job); state.data.jobs = state.data.jobs.slice(0, 50);
  const controller = new AbortController(); controllers.set(job.id, controller); await persist();
  (async () => {
    try {
      const plan = dlcId ? { package: game.package, binaryId: game.binaryId, version: game.version, files: [] } : await api.plan(id, binaryId, { optional });
      if (dlcId) {
        if (!game.package) throw new Error('Download the base game before its add-ons.');
        const dlc = (await api.dlc(id)).find(d => d.id === dlcId);
        if (!dlc?.owned) throw new Error('Meta did not confirm ownership of this add-on.');
        if (!dlc.files.length) throw new Error('This add-on has no separately downloadable files; it may be included in the base game.');
        plan.files = dlc.files;
      }
      const target = portableOutput(portable, path.join(state.data.settings.downloadDir, appId(id), appId(plan.binaryId)));
      for (const file of plan.files) safeName(file.name);
      // Files of this version that are already downloaded (e.g. when optional
      // files are added later) are kept instead of downloaded again.
      const kept = new Map();
      if (!dlcId && game.binaryId === plan.binaryId) {
        for (const file of plan.files) {
          const record = (game.files || []).find(f => f.name === file.name);
          const destination = portableOutput(portable, path.join(target, safeName(file.name)));
          if (record?.sha256 && record.path === destination && record.kind === file.kind && Number(file.size) > 0 && record.size === Number(file.size) &&
            (await fs.stat(destination).catch(() => null))?.size === record.size) kept.set(file.name, { name: file.name, path: destination, kind: file.kind, size: record.size, sha256: record.sha256 });
        }
      }
      await checkSpace(target, plan.files.filter(f => !kept.has(f.name)).reduce((n, f) => n + Number(f.size || 0), 0));
      job.total = plan.files.reduce((n, f) => n + Number(f.size || 0), 0); job.status = 'downloading';
      await persist();
      const files = [];
      let completed = 0, lastUpdate = 0;
      for (const file of plan.files) {
        controller.signal.throwIfAborted();
        job.stage = file.name;
        if (kept.has(file.name)) { files.push(kept.get(file.name)); completed += kept.get(file.name).size; job.completed = completed; continue; }
        const destination = portableOutput(portable, path.join(target, safeName(file.name)));
        const result = await downloadFile({ url: await api.downloadUrl(file), destination, size: Number(file.size || 0), signal: controller.signal,
          progress: (bytes, total) => { job.completed = completed + bytes; if (!job.total) job.currentTotal = total;
            if (Date.now() - lastUpdate > 200) { changed(); lastUpdate = Date.now(); } } });
        completed += result.bytes;
        files.push({ name: file.name, path: destination, kind: file.kind, size: result.bytes, sha256: result.sha256 });
      }
      if (!dlcId) {
        const apk = files.find(f => f.kind === 'apk');
        const metadata = await runtime.inspect(apk.path);
        if (metadata.package !== plan.package) throw new Error('Downloaded APK package does not match the selected build.');
        // Adding files to the same version keeps the patched APK made from it.
        const keepPatched = kept.has(apk.name) && game.patched && game.apk && game.apk !== apk.path && await exists(game.apk);
        Object.assign(game, { package: metadata.package, activity: metadata.activity, apk: keepPatched ? game.apk : apk.path, patched: keepPatched || metadata.patched,
          version: metadata.version, versionCode: metadata.versionCode, binaryId: plan.binaryId, files, downloaded: true });
      } else {
        game.files = [...(game.files || []).filter(f => !files.some(n => n.name === f.name)), ...files];
      }
      state.put(game);
      job.completed = completed; job.total = completed; job.status = 'complete'; job.stage = dlcId ? 'Add-on downloaded' : 'Ready to install';
    } catch (error) { job.status = controller.signal.aborted ? 'cancelled' : 'failed'; job.error = message(error); }
    finally { controllers.delete(job.id); await persist(); }
  })();
  return job.id;
}

// An APK and the expansion files sideloaded beside it (findCompanionAssets).
// Without companions the game keeps the content files it already has.
async function importApk(file, inspect, { signal, update }) {
  const metadata = await inspect(file);
  const companions = await findCompanionAssets(file, metadata.package);
  if (companions.length) update(`Copying ${companions.length} expansion file${companions.length === 1 ? '' : 's'}`);
  const [apk, ...carried] = await carryPortableFiles(portable, state.data.settings.downloadDir, [file, ...companions.map(asset => asset.file)], signal);
  if (!companions.length) return { ...metadata, apk, downloaded: true };
  const files = [];
  for (const [index, asset] of companions.entries()) {
    update(`Verifying ${asset.name}`);
    files.push(await fileRecord(carried[index], asset.name, /\.obb$/i.test(asset.name) ? 'obb' : 'asset', asset.destination, signal));
  }
  return { ...metadata, apk, files, downloaded: true };
}

// adb comes with the emulator's setup; without it, it is fetched on first use.
let platformTools;
const quest = () => new Quest(runtime.settings, run, { prepare: () => ensurePlatformTools(runtime.settings.sdk, platformTools) });

async function importTransfer(kind, input) {
  if (busy || controllers.size) throw new Error('Wait for current transfers and installations to finish.');
  if (kind === 'zip' && runtime.child) throw new Error('Close the running game before installing.');
  busy = true;
  const job = { id: randomUUID(), kind, gameId: `local:${input.package || 'zip'}`, name: input.package || path.basename(input.file),
    status: kind === 'apk' ? 'importing' : 'downloading', stage: kind === 'apk' ? 'Reading APK' : 'Preparing import', completed: 0, total: 0 };
  const controller = new AbortController(); controllers.set(job.id, controller);
  state.data.jobs.unshift(job);
  try { await persist(); } catch (error) { busy = false; controllers.delete(job.id); throw error; }
  void (async () => {
    let last = 0;
    const notify = () => { if (Date.now() - last > 150) { last = Date.now(); changed(); } };
    const options = { signal: controller.signal,
      update: stage => { job.stage = stage; notify(); },
      progress: (completed, total) => { job.completed = completed; job.total = total; job.progressUnit = kind === 'zip' ? 'files' : 'bytes'; notify(); } };
    try {
      const inspect = (file, flags) => runtime.inspect(file, flags);
      portableOutput(portable, state.data.settings.downloadDir);
      const imported = kind === 'quest'
        ? await quest().pullGame(input.serial, input.package, state.data.settings.downloadDir, inspect, options)
        : kind === 'apk' ? await importApk(input.file, inspect, options)
        : await importGameArchive(input.file, state.data.settings.downloadDir, inspect, options);
      controller.signal.throwIfAborted();
      const imports = Array.isArray(imported) ? imported : [imported];
      // Validate the whole archive before persisting or installing any game.
      const games = imports.map(imported => {
        const existing = state.data.games.find(g => g.package === imported.package);
        return state.put({ ...imported, id: existing?.id || imported.id, source: existing?.source || imported.source,
        importedFrom: kind, installed: existing?.installed || false });
      });
      job.gameId = games[0].id; job.name = games.length > 1 ? `${games.length} games` : games[0].name; job.completed = job.total;
      await persist();
      if (kind === 'zip' && buildProfile.emulatorEnabled && !setup?.status.directOnly) {
        Object.assign(job, { status: 'installing', stage: 'Starting Android', completed: 0, total: 0, progressUnit: 'bytes' }); changed();
        // A cancelled extraction never reaches installation. After this point the
        // job remains an install, so its APK/asset transaction is not interrupted.
        for (const [index, game] of games.entries()) {
          await runtime.install(game, (stage, progress) => { Object.assign(job, { stage: `${index + 1}/${games.length} ${game.name}: ${stage}`, completed: 0, total: 0, progressUnit: 'bytes' }, progress); changed(); });
          game.installed = true;
          await persist();
        }
      }
      job.status = 'complete'; job.stage = unixHost ? 'Ready to install' : windowsHle ? 'Imported, ready to install' : !buildProfile.emulatorEnabled || setup?.status.directOnly ? 'Imported for direct mode' : kind === 'zip' ? 'Installed' : 'Ready to install';
    } catch (error) { job.status = controller.signal.aborted ? 'cancelled' : 'failed'; job.error = message(error); }
    finally { controllers.delete(job.id); busy = false; await persist(); }
  })().catch(error => { console.error(message(error)); });
  return job.id;
}

async function bootstrap() {
// The profiles describe patches and switches of the older Windows backends; the
// HLE runtime runs the store APK and knows none of them.
compatibilityProfiles = windowsHle ? [] : await loadCompatibilityProfiles(path.join(directory, 'core/game-compatibility.json'));
state = new State(app.getPath('userData')); await state.load({ portableRoot: portable });
metaSession = new MetaSession(state.directory, { portable: Boolean(portable), safeStorage });
const pendingRuntime = await state.pendingRuntime();
const components = JSON.parse(await fs.readFile(path.join(directory, 'core/components.json'), 'utf8'));
platformTools = components.find(c => c.id === 'platform-tools');
state.data.settings = { sdk: path.join(process.env.LOCALAPPDATA || '', 'Android/Sdk'), avd: 'axrb-games-api34', port: 5580,
  memoryMB: 8192, cpuCores: 4, textureMode: 'gpu', downloadDir: path.join(portable || app.getPath('downloads'), portable ? 'downloads' : buildProfile.productName), ovrportCli: '',
  precomposeProjectionLayers: false, directTranslator: 'dynarmic', directGles: true,
  guestClock: 'Auto', ...state.data.settings };
migrateClockPolicy(state.data.settings);
await state.save();
portableOutput(portable, state.data.settings.downloadDir);
const runtimeOutput = (text, metadata) => liveDiagnostics?.write('launcher', text, { tag: 'runtime', ...metadata });
if (frameHost) {
  runtime = new FrameRuntime(root, state.data.settings, (text, metadata) => liveDiagnostics?.write('launcher', text, { tag: 'frame', ...metadata }),
    { steam: new FrameSteam(), resources: frameFiles });
} else if (waydroidHost) {
  waydroidCli = new WaydroidCli({ cli: linuxFiles.cli, onOutput: (text, metadata) => liveDiagnostics?.write('launcher', text, { tag: 'waydroid', ...metadata }) });
  runtime = new WaydroidRuntime(root, state.data.settings, runtimeOutput, { cli: waydroidCli, resources: linuxFiles });
} else if (hleHost) {
  runtime = new HleRuntime(root, state.data.settings, runtimeOutput, { cli: new HleCli({ container: hleFiles.container, containers: () => hleFiles.containers }), resources: hleFiles });
} else runtime = new Runtime(root, state.data.settings, runtimeOutput, { emulatorEnabled: buildProfile.emulatorEnabled });
if (!smoke && (!buildProfile.emulatorEnabled || app.isPackaged || pendingRuntime || state.data.settings.managedDirectory || !await exists(path.join(state.data.settings.sdk, 'emulator/emulator.exe')))) {
  const managed = pendingRuntime?.directory || state.data.settings.managedDirectory || path.join(portable || localData, buildProfile.runtimeDirectory);
  portableOutput(portable, managed);
  // The setup receipt persists the managed root; derive all runtime paths from
  // it on every launch so a previous install never falls back to the user's
  // unrelated default SDK, AVD or emulator port.
  Object.assign(runtime.settings, { sdk: path.join(managed, 'sdk'), avd: 'axrb-managed-api36', port: 5584 });
  setup = new (frameHost ? FrameSetup : waydroidHost ? WaydroidSetup : hleHost ? HleSetup : buildProfile.emulatorEnabled ? Setup : DirectSetup)({ root, portableRoot: portable, programRoot, cli: waydroidCli, resources: hleHost ? hleFiles : linuxFiles, java: frameFiles?.java, directory: managed, currentDirectory: state.data.settings.managedDirectory || managed,
    recommendedDirectory: path.join(portable || localData, buildProfile.runtimeDirectory),
    recommendedDownloadDirectory: path.join(portable || app.getPath('downloads'), portable ? 'downloads' : buildProfile.productName),
    resumableDirectory: pendingRuntime?.directory || '', runtime, components,
    select: value => state.stageRuntime(portableOutput(portable, value)),
    stage: (value, installed) => state.stageRuntime(value, installed),
    save: async (value, installed) => {
      await state.commitRuntime(value, runtime.settings, installed);
      changed();
    }, changed, debug,
    onOutput: (text, metadata) => liveDiagnostics?.write('launcher', text, { tag: 'setup', ...metadata }) });
  setup.environment();
  // Both follow the runtime folder, which setup may still change.
  if (waydroidHost) Object.defineProperties(runtime, {
    stagingDirectory: { get: () => path.join(setup.directory, 'waydroid-staging') },
    logDirectory: { get: () => path.dirname(sessionRecordPath()) },
  });
  if (pendingRuntime?.installed && (await setup.inspect().catch(() => null))?.ready) {
    await state.commitRuntime(managed, runtime.settings, new Set(pendingRuntime.installed));
    setup.currentDirectory = managed;
  }
}
liveDiagnostics = new LiveDiagnostics({
  directory: path.join(state.directory, 'diagnostics'),
  getConfig: () => ({ emulatorEnabled: buildProfile.emulatorEnabled, sdk: runtime.settings.sdk, avd: runtime.settings.avd, port: runtime.settings.port, dataHome: process.env.AXRB_DATA_HOME || path.join(root, 'out') }),
  // Setup owns ADB while it installs or boots Android, and every operation
  // behind the exclusive gate drives it too. Capture keeps watching, but
  // leaves starting the server to them rather than forking a competitor.
  adbBusy: () => busy || Boolean(setup?.status?.active),
  onUpdate: () => { if (window && !window.isDestroyed()) window.webContents.send('axrb:diagnostics'); },
});
await liveDiagnostics.start();
emulatorWatchdog = new EmulatorWatchdog({
  getStatus: () => runtime.status(),
  onChange: () => changed(),
  onTransition: state => liveDiagnostics.append('launcher', state.detail, { tag: 'watchdog', level: state.phase === 'unknown' ? 'W' : 'I' }),
});
if (buildProfile.emulatorEnabled) emulatorWatchdog.start();
// Reclaiming the drive must never delay or fail startup, and anything a live
// run is still using is far newer than the cutoff.
if (portable) void sweepPortableTemp(portable)
  .then(removed => { if (removed) liveDiagnostics?.write('launcher', `Removed ${removed} stale portable temporary ${removed === 1 ? 'entry' : 'entries'}.\n`, { tag: 'runtime' }); })
  .catch(error => liveDiagnostics?.write('launcher', `Portable temporary sweep failed: ${message(error)}\n`, { tag: 'runtime' }));
token = await metaSession.load();
// Linux window managers take a PNG; the ICO stores its sizes as PNG images.
const windowIcon = unixHost ? nativeImage.createFromBuffer(icoPngImages(await fs.readFile(path.join(directory, 'assets/axrb.ico')))[0].png) : path.join(directory, 'assets/axrb.ico');
window = new BrowserWindow({ width: 1320, height: 880, minWidth: 920, minHeight: 640, title: buildProfile.productName, icon: windowIcon, backgroundColor: '#141414',
  autoHideMenuBar: true, webPreferences: { preload: path.join(directory, 'preload.cjs'), sandbox: true, contextIsolation: true, nodeIntegration: false } });
window.on('close', event => {
  if (quitting) return;
  event.preventDefault();
  void requestClose();
});
window.webContents.setWindowOpenHandler(() => ({ action: 'deny' }));
window.webContents.on('will-navigate', event => event.preventDefault());
window.webContents.session.setPermissionRequestHandler((_wc, _permission, callback) => callback(false));
handler('state', () => publicState());
handler('diagnosticsRead', (afterId = 0, afterEviction = null) => {
  if (!Number.isSafeInteger(afterId) || afterId < 0) throw new Error('Invalid diagnostic cursor.');
  if (afterEviction !== null && (!Number.isSafeInteger(afterEviction) || afterEviction < 0)) throw new Error('Invalid diagnostic cursor.');
  // A reader without an eviction cursor starts from a full snapshot.
  return liveDiagnostics.snapshot(afterId, afterEviction ?? -1);
});
handler('copyText', text => {
  if (typeof text !== 'string' || Buffer.byteLength(text, 'utf8') > 4 * 1024 * 1024) throw new Error('Clipboard text is too large.');
  return clipboard.writeText(text);
});
handler('setupCheck', () => setup?.check());
handler('setupStart', options => setup?.start(options));
handler('setupCancel', () => setup?.cancel());
handler('setupSkip', options => setup?.skipEmulator(options));
handler('setupResume', async () => {
  if (busy || runtime.child) throw new Error('Close the running game before setting up the Android emulator.');
  return setup?.resumeEmulatorSetup();
});
handler('chooseSetupArchives', async () => {
  if (setup?.status.active) throw new Error('Wait until setup is ready to select archives.');
  const choice = await dialog.showOpenDialog(window, { title: 'Use downloaded Android setup files',
    properties: ['openFile', 'multiSelections'], filters: [{ name: 'Android setup archives', extensions: ['zip'] }] });
  if (choice.canceled) return null;
  if (choice.filePaths.length > components.length) throw new Error(`Select at most ${components.length} Android setup archives.`);
  return identifyArchives(choice.filePaths, components);
});
handler('setupLicense', async () => { const error = await shell.openPath(path.join(app.isPackaged ? process.resourcesPath : directory, 'licenses/android-sdk.txt')); if (error) throw new Error(error); });
// Linux: Waydroid's current state for Settings, and setup again (for example
// after Waydroid was updated or reset) with the installed image kept.
handler('waydroidStatus', async () => {
  if (!waydroidHost) throw new Error('Waydroid is used only by the Linux build.');
  const waydroid = await setup.inspectWaydroid();
  setup.status.waydroid = waydroid; changed();
  return waydroid;
});
handler('waydroidSetup', async options => {
  if (!waydroidHost) throw new Error('Waydroid is used only by the Linux build.');
  if (busy || runtime.child) throw new Error('Close the running game and finish current tasks first.');
  const image = options?.image === 'a16' ? 'a16' : 'keep';
  return setup.start({ image, confirmReplace: options?.confirmReplace === true });
});
handler('frameStatus', async () => {
  if (!frameHost) throw new Error('Only the Steam Frame build uses Lepton.');
  const frame = await setup.inspectFrame();
  setup.status.frame = frame; changed();
  return frame;
});
handler('frameInstallLepton', () => { if (!frameHost) throw new Error('Only the Steam Frame build uses Lepton.'); setup.installLepton(); });
handler('frameRestartSteam', () => exclusive(async () => {
  if (!frameHost) throw new Error('Only the Steam Frame build uses Steam shortcuts.');
  if (runtime.child) throw new Error('Close the running game first.');
  await runtime.steam.restart();
}));
handler('frameAccount', async account => {
  if (!frameHost) throw new Error('Only the Steam Frame build uses Steam shortcuts.');
  const { accounts } = await runtime.environment();
  if (!accounts.some(item => item.id === account)) throw new Error('Choose one of the Steam accounts on this device.');
  state.data.settings.frameAccount = account; runtime.settings.frameAccount = account;
  await persist();
  return setup.check();
});
handler('login', async () => { await login(); return syncMeta(); });
handler('logout', async () => {
  for (const controller of controllers.values()) controller.abort();
  token = ''; account = '';
  await metaSession.clear();
  changed();
});
handler('sync', async () => { const online = await syncInstalled(); const result = token ? await syncMeta() : null; return { online, meta: result }; });
handler('search', async text => { const games = await new QuestStore(token).search(text); for (const game of games) searchResults.set(game.id, game); return games; });
handler('add', async id => { const game = searchResults.get(appId(id)); if (!game) throw new Error('Search for this app again.'); const existing = state.data.games.find(g => g.id === game.id); if (!existing) state.put(game); await persist(); return game.id; });
handler('lookup', async input => { const game = await store().details(appId(input)); state.put(game); await persist(); return game.id; });
// Versions for the download dialog, the current release first. `released`:
// the version was in a release channel (most uploads never were).
handler('builds', id => store().builds(appId(id)).then(items => items.map((b, index) => ({ id: String(b.id), version: b.version, code: b.version_code ?? b.versionCode,
  created: Number(b.created_date) || null, channels: nodes(b.binary_release_channels).map(c => c.channel_name).filter(name => typeof name === 'string'),
  current: index === 0 }))));
// The devices each version is tagged for; tags of a version never change.
const deviceTags = new Map();
handler('buildDevices', async (id, binaryIds) => {
  if (!Array.isArray(binaryIds) || binaryIds.length > 50 || !binaryIds.every(b => typeof b === 'string' && /^\d{1,30}$/.test(b))) throw new Error('Invalid version selection.');
  const key = b => `${appId(id)}:${b}`;
  const missing = [...new Set(binaryIds)].filter(b => !deviceTags.has(key(b)));
  if (missing.length) for (const [b, devices] of Object.entries(await store().devices(appId(id), missing))) deviceTags.set(key(b), devices);
  return Object.fromEntries(binaryIds.map(b => [b, deviceTags.get(key(b))]));
});
handler('download', (id, binaryId, optional) => downloadGame(appId(id), binaryId, undefined, optionalFiles(optional)));
// The version's size and the files Meta does not mark as required, for the download dialog.
handler('downloadOptions', (id, binaryId) => store().plan(appId(id), binaryId).then(plan => ({ binaryId: plan.binaryId, version: plan.version,
  files: plan.files.length, bytes: plan.files.reduce((n, f) => n + f.size, 0), optional: plan.optional.map(({ id, name, size, type }) => ({ id, name, size, type })) })));
handler('dlc', id => store().dlc(appId(id)).then(items => items.map(({ files, ...item }) => ({ ...item, fileCount: files.length, bytes: files.reduce((n, f) => n + f.size, 0) }))));
handler('downloadDlc', (id, dlcId) => downloadGame(appId(id), null, appId(dlcId)));
handler('cancel', id => { if (['queued', 'downloading', 'importing', 'exporting'].includes(state.data.jobs.find(j => j.id === id)?.status)) controllers.get(id)?.abort(); });
handler('retry', id => { const job = state.data.jobs.find(j => j.id === id); if (!job || !['failed', 'interrupted', 'cancelled'].includes(job.status)) throw new Error('This task cannot be retried.'); return downloadGame(job.gameId, job.binaryId, job.dlcId, job.optional || []); });
handler('import', async () => {
  if (busy) throw new Error('Wait for the current task to finish.');
  const result = await dialog.showOpenDialog(window, { title: 'Import an Android game', filters: [{ name: 'Android APK', extensions: ['apk'] }], properties: ['openFile'] });
  if (result.canceled) return;
  return importTransfer('apk', { file: result.filePaths[0] });
});
handler('questDevices', () => quest().devices());
handler('questGames', async serial => (await quest().games(serial)).map(game => {
  const known = state.data.games.find(g => g.package === game.package);
  return { ...game, name: known?.name || game.name, downloaded: Boolean(known?.downloaded), image: known?.image || '' };
}));
handler('questImport', (serial, packageName) => importTransfer('quest', { serial, package: packageName }));
handler('importZip', async () => {
  if (busy) throw new Error('Wait for the current task to finish.');
  const result = await dialog.showOpenDialog(window, { title: buildProfile.emulatorEnabled ? 'Install game ZIP' : 'Import game ZIP', filters: [{ name: 'Game ZIP', extensions: ['zip'] }], properties: ['openFile'] });
  if (!result.canceled) return importTransfer('zip', { file: result.filePaths[0] });
});
handler('exportGames', async ids => {
  if (busy || controllers.size) throw new Error('Wait for current transfers and installations to finish.');
  if (!Array.isArray(ids) || !ids.length || ids.length > 1000 || ids.some(id => typeof id !== 'string') || new Set(ids).size !== ids.length) throw new Error('Select between 1 and 1000 games.');
  const games = ids.map(getGame);
  busy = true; changed();
  let job, controller;
  try {
    const result = await dialog.showSaveDialog(window, { title: `Export ${games.length} game${games.length === 1 ? '' : 's'}`, defaultPath: path.join(app.getPath('downloads'), games.length === 1 ? gameExportFilename(games[0].name) : 'AXRB-games.zip'), filters: [{ name: 'Game ZIP', extensions: ['zip'] }] });
    if (result.canceled || !result.filePath) { busy = false; changed(); return; }
    job = { id: randomUUID(), kind: 'export', name: games.length === 1 ? games[0].name : `${games.length} games`, status: 'exporting', stage: 'Checking game files', completed: 0, total: 0 };
    controller = new AbortController(); controllers.set(job.id, controller);
    state.data.jobs.unshift(job); await persist();
    void (async () => {
      let last = 0;
      const notify = () => { if (Date.now() - last > 150) { last = Date.now(); changed(); } };
      try {
        await exportGamesZip(games, result.filePath, (file, options) => runtime.inspect(file, options), {
          signal: controller.signal, update: stage => { job.stage = stage; notify(); },
          progress: (completed, total) => { Object.assign(job, { completed, total }); notify(); }
        });
        job.status = 'complete'; job.stage = `Saved to ${result.filePath}`;
      } catch (error) { job.status = controller.signal.aborted ? 'cancelled' : 'failed'; job.error = message(error); }
      finally { controllers.delete(job.id); busy = false; await persist(); }
    })().catch(error => console.error(message(error)));
    return job.id;
  } catch (error) { if (job) controllers.delete(job.id); busy = false; changed(); throw error; }
});
handler('importAssets', id => exclusive(async () => {
  const game = getGame(id);
  const result = await dialog.showOpenDialog(window, { title: 'Add expansion files / DLC assets', properties: ['openFile', 'multiSelections'] });
  if (result.canceled) return;
  const files = [];
  // Android installs expansion files by name, so two selections sharing one is
  // a mistake to report rather than an ambiguous pair of library entries.
  const chosen = result.filePaths.map(file => path.basename(file));
  const duplicate = chosen.find((name, index) => chosen.indexOf(name) !== index);
  if (duplicate) throw new Error(`Selected two files named "${duplicate}". Add one of them at a time.`);
  // Expansion files go to Android/obb/<package>; a main/patch OBB named for another game is a wrong pick.
  if (game.package) for (const name of chosen) if (/\.obb$/i.test(name)) classifyAsset(name, game.package);
  const carried = await carryPortableFiles(portable, state.data.settings.downloadDir, result.filePaths, shutdown.signal);
  for (const file of carried) files.push({ path: file, name: safeName(path.basename(file)), kind: file.endsWith('.obb') ? 'obb' : 'asset', size: (await fs.stat(file)).size });
  game.files = [...(game.files || []).filter(f => !files.some(n => n.name === f.name)), ...files]; await persist();
}));
// The APK the HLE runtime gets. A game patched with OVRPort for the older ways
// to play on Windows runs from its original, which the patch left where it was.
const hleApk = game => windowsHle && game.patched && game.sourceApk && existsSync(game.sourceApk) ? game.sourceApk : game.apk;
async function installGame(id) {
  const game = getGame(id);
  if (frameHost && (!game.framePatched || !game.patched)) {
    if ((game.files || []).some(file => file.kind === 'split')) throw new Error('Lepton runs a single APK, and this game is split into several. Use a build of the game as one APK (Meta store downloads are).');
    const compatibility = resolveCompatibility(compatibilityProfiles, game);
    await patchGame(id, compatibility.status === 'matched' ? undefined : await recommendedPatches());
  }
  // Verify downloaded artifacts before any installation; imported APKs remain user-managed.
  for (const file of game.files || []) if (file.sha256) {
    const hash = createHash('sha256'), handle = await fs.open(file.path);
    try { for await (const chunk of handle.createReadStream()) hash.update(chunk); } finally { await handle.close(); }
    if (hash.digest('hex') !== file.sha256) throw new Error(`${file.name} changed since download. Download it again.`);
  }
  const job = { id: randomUUID(), gameId: id, name: game.name, status: 'installing', stage: 'Preparing install' }; state.data.jobs.unshift(job); await persist();
  let result;
  try { result = await runtime.install(hleHost ? { ...game, apk: hleApk(game) } : game, (stage, progress) => { Object.assign(job, { stage, completed: 0, total: 0, progressUnit: 'bytes' }, progress); changed(); }); game.installed = true; job.status = 'complete'; job.stage = 'Installed';
    if (frameHost) Object.assign(game, { frameApk: game.apk, frameAppId: result.appid, frameInstalledAt: Date.now() });
    // Waydroid has no package query for the launcher, so the library remembers
    // which APK it installed; Play reinstalls after a new patch or download.
    if (waydroidHost) game.waydroidApk = game.apk;
    // The same for the HLE runtime: Play reinstalls a container whose APK changed.
    if (hleHost) game.hleApk = hleApk(game); }
  catch (error) { job.status = 'failed'; job.error = message(error); throw error; }
  finally { await persist(); }
  if (frameHost && result?.steamRunning) await offerSteamRestart(`${game.name} was added to Steam.`);
}
handler('install', id => exclusive(() => installGame(id)));
// Steam keeps its own copy of the shortcuts and writes it back when it exits,
// so it has to restart to show (and keep) a change. AXRB also restores its
// shortcuts at startup while Steam is closed.
async function offerSteamRestart(what) {
  const { response } = await dialog.showMessageBox(window, { type: 'question', title: 'Restart Steam?',
    message: `${what} Restart Steam to show the change?`,
    detail: 'Steam is running and only reads its library shortcuts when it starts. If you restart it later, AXRB restores the shortcut the next time it opens while Steam is closed.',
    buttons: ['Restart Steam', 'Later'], defaultId: 0, cancelId: 1, noLink: true });
  if (response !== 0) return false;
  await runtime.steam.restart();
  return true;
}
// Without a name: the settings the runtime keeps for this game. With one: changes it.
handler('gameSettings', (id, name, value) => {
  const game = getGame(id);
  if (!windowsHle || !game.installed) throw new Error('This game has no settings here.');
  return name === undefined ? runtime.gameSettings(game) : exclusive(() => runtime.changeGameSetting(game, name, value));
});
handler('uninstall', id => exclusive(async () => {
  const game = getGame(id);
  if (!game.installed) throw new Error('Game is not installed.');
  if (runtime.child) throw new Error('Close the running game before uninstalling.');
  // Scoped to this game's own jobs, matching the UI's own activeJob check
  // (game-details.jsx): an unrelated game's download must not block this one.
  if (state.data.jobs.some(j => j.gameId === id && ['queued', 'downloading', 'installing', 'patching', 'importing', 'uninstalling'].includes(j.status))) {
    throw new Error('Finish this game’s transfer before uninstalling.');
  }
  if (frameHost) {
    const { response } = await dialog.showMessageBox(window, { type: 'warning', title: 'Uninstall game', message: `Uninstall ${game.name}?`,
      detail: 'Removes the game from Lepton and its Steam shortcut. Saves are in the game\u2019s lepton-data folder; keep them to find them again after a reinstall. Downloaded APKs and assets stay on this device.',
      buttons: ['Cancel', 'Uninstall, keep saves', 'Uninstall and delete saves'], defaultId: 0, cancelId: 0, noLink: true });
    if (response === 0) return false;
    const job = { id: randomUUID(), kind: 'uninstall', gameId: id, name: game.name, status: 'uninstalling', stage: 'Preparing uninstall' };
    state.data.jobs.unshift(job); await persist();
    let result;
    try {
      result = await runtime.uninstall(game, stage => { job.stage = stage; changed(); }, { keepSaves: response === 1 });
      Object.assign(game, { installed: false, frameApk: undefined, frameAppId: undefined }); job.status = 'complete'; job.stage = 'Uninstalled';
    } catch (error) { job.status = 'failed'; job.error = message(error); }
    finally { await persist(); }
    if (result?.steamRunning) await offerSteamRestart(`${game.name} was removed from Steam.`).catch(() => {});
    return job.status === 'complete';
  }
  const answer = await dialog.showMessageBox(window, { type: 'warning', title: 'Uninstall game',
    message: `Uninstall ${game.name}?`, detail: waydroidHost ? 'Removes the game and its saved data from Waydroid. Downloaded APKs and assets stay on your PC.' : macHost ? 'Removes the game\u2019s container, including its saved data. Downloaded APKs and assets stay on your Mac.' : windowsHle ? 'Removes the installed game and its saved data. Downloaded APKs and assets stay on your PC.' : 'Removes the game and its saved data from AXRB’s Android emulator. Downloaded APKs and assets stay on your PC.',
    buttons: ['Cancel', 'Uninstall'], defaultId: 0, cancelId: 0, noLink: true });
  if (answer.response !== 1) return false;
  const job = { id: randomUUID(), kind: 'uninstall', gameId: id, name: game.name, status: 'uninstalling', stage: 'Preparing uninstall' };
  state.data.jobs.unshift(job); await persist();
  try {
    await runtime.uninstall(game, stage => { job.stage = stage; changed(); });
    game.installed = false; job.status = 'complete'; job.stage = 'Uninstalled';
  } catch (error) { job.status = 'failed'; job.error = message(error); }
  finally { await persist(); }
  return job.status === 'complete';
}));
handler('removeImported', id => exclusive(async () => {
  const game = getGame(id);
  if (game.source === 'meta' || !game.apk) throw new Error('Only locally imported apps can be deleted here.');
  if (runtime.child) throw new Error('Close the running game before deleting it.');
  if (state.data.jobs.some(j => j.gameId === id && ['queued', 'downloading', 'installing', 'patching', 'importing', 'uninstalling'].includes(j.status))) {
    throw new Error('Finish this game’s transfer before deleting it.');
  }
  const answer = await dialog.showMessageBox(window, { type: 'warning', title: 'Delete imported app',
    message: `Delete ${game.name}?`,
    detail: frameHost ? `${game.installed ? 'This removes the game from Lepton and Steam, including its saves, and deletes' : 'Deletes'} imported files copied into AXRB-Emulatorless storage. An original APK selected from outside AXRB will not be deleted.`
      : waydroidHost ? `${game.installed ? 'This uninstalls the app from Waydroid, including its Android app data and saves, and deletes' : 'Deletes'} imported files copied into AXRB-Emulatorless storage. An original APK selected from outside AXRB will not be deleted.`
      : hleHost ? `${game.installed ? 'This removes the app\u2019s container, including its saves, and deletes' : 'Deletes'} imported files copied into AXRB-Emulatorless storage. An original APK selected from outside AXRB will not be deleted.`
      : !buildProfile.emulatorEnabled ? 'Deletes imported files copied into AXRB-Emulatorless storage. Your Direct saves and original APK remain on your PC.' : 'This uninstalls the app from AXRB’s Android emulator and deletes imported files copied into AXRB-managed storage. Android app data and saves will be lost. An original APK selected from outside AXRB will not be deleted.',
    buttons: ['Cancel', 'Delete app'], defaultId: 0, cancelId: 0, noLink: true });
  if (answer.response !== 1) return false;
  if ((buildProfile.emulatorEnabled || waydroidHost || frameHost || hleHost) && game.installed) await runtime.uninstall(game, () => {}, { keepSaves: false });
  await removeManagedImportFiles(game, state.data.settings.downloadDir);
  state.data.games = state.data.games.filter(item => item !== game);
  await persist();
  return true;
}));
handler('patch', (id, selected) => exclusive(() => patchGame(id, selected)));
// The recommended patches of the configured CLI, as the details dialog
// preselects them; used when a Frame install has to patch first.
async function recommendedPatches() {
  return (await ovrport.patches(await configuredCli())).filter(item => item.recommended).map(item => ({ name: item.name, arguments: [] }));
}
async function patchGame(id, selected) {
  const game = getGame(id), cli = await configuredCli();
  if (!game.apk) throw new Error('Download or import the APK first.');
  // Patch from the original APK every time. After a patch game.apk points at
  // the patched copy, and patching that again stacks OVRPort's changes onto
  // its own output (base-axrb-axrb.apk).
  // Older builds kept only the patched copy's path, and that copy may since
  // have been deleted while the original still sits beside where it was.
  const present = await exists(game.apk);
  let input = game.apk, identity = present ? await runtime.inspect(input) : null;
  if (!identity || identity.patched) {
    const original = await findOriginalApk(game, identity ?? { versionCode: game.versionCode }, file => runtime.inspect(file), { searchRoots: [state.data.settings.downloadDir] });
    if (!original) throw new Error(present
      ? 'This APK is already patched and its original is no longer available. Download or import the original APK to patch it again.'
      : "This game's APK is no longer on disk. Download or import it again to patch it.");
    ({ file: input, identity } = original);
  }
  game.sourceApk = input;
  if (identity.package !== game.package) throw new Error('APK package no longer matches this game; import it separately.');
  Object.assign(game, { version: identity.version, versionCode: identity.versionCode, activity: identity.activity, patched: input === game.apk ? identity.patched : true });
  await persist();
  const compatibility = resolveCompatibility(compatibilityProfiles, identity);
  let patchArgs;
  if (compatibility.status === 'matched') {
    if (selected !== undefined) throw new Error('This game now has a verified compatibility profile. Reopen its details to patch.');
    patchArgs = compatibilityPatchArgs(compatibility);
    if (patchArgs.length) await ovrport.requireProfiles(cli, compatibility.profile.ovrport?.extraPatches ?? []);
  } else {
    if (selected === undefined) return { patches: await ovrport.patches(cli) };
    patchArgs = selectedPatchArgs(await ovrport.patches(cli), selected);
  }
  const outputDirectory = portableOutput(portable, portable
    ? path.join(state.data.settings.downloadDir, 'patched', game.package)
    : path.join(path.dirname(input), 'axrb-patched'));
  const output = portableOutput(portable, path.join(outputDirectory, `${path.basename(input, path.extname(input))}-axrb.apk`));
  // A re-patch produces the same file name as the APK the game uses now, and
  // OVRPort streams straight into its output. Stage it, so a failed or
  // cancelled run leaves the working APK untouched.
  // A run that timed out can leave its staging folder behind while java still
  // holds the file, and a quit skips the cleanup below. Patches never overlap,
  // so any staging folder left over now is dead.
  for (const entry of await fs.readdir(outputDirectory).catch(() => [])) {
    if (entry.startsWith('.staging-')) await fs.rm(path.join(outputDirectory, entry), { recursive: true, force: true }).catch(() => {});
  }
  const staging = path.join(outputDirectory, `.staging-${randomUUID().slice(0, 8)}`);
  // On the Frame OVRPort patches a copy that already carries the OpenXR
  // compatibility layer (same file name, so the output name is unchanged).
  const patchInput = frameHost ? path.join(staging, 'input', path.basename(input)) : input;
  const args = ['patch', `--input=${patchInput}`, `--output=${staging}`, '--output-name={filename}-axrb.apk', ...(frameHost ? withLauncherEntry(patchArgs) : patchArgs)];
  try {
    await fs.mkdir(staging, { recursive: true });
    if (frameHost) { await fs.mkdir(path.dirname(patchInput), { recursive: true }); await runtime.injectCompatLayer(input, patchInput); }
    await ovrport.run(cli, args, { timeout: 20 * 60 * 1000 });
    const staged = path.join(staging, path.basename(output));
    const metadata = await runtime.inspect(staged);
    if (metadata.package !== game.package) throw new Error('Patched APK changed its package name; import it separately.');
    await fs.rename(staged, output);
    Object.assign(game, { apk: output, patched: true, version: metadata.version, versionCode: metadata.versionCode, activity: metadata.activity });
    if (frameHost) game.framePatched = true;
  } finally { await fs.rm(staging, { recursive: true, force: true }).catch(() => {}); }
  await persist();
  return { profileLabel: compatibility.status === 'matched' ? compatibility.label : null };
}
// Direct mode needs the Android system libraries once (setup's runtime
// folder, beside the emulator's files), then reads the game where it is.
async function prepareDirect(game, compatibility) {
  const files = directLaunchFiles(game, compatibility);
  const paths = directPaths(root, setup?.directory || state.data.settings.managedDirectory || path.join(portable || localData, buildProfile.runtimeDirectory));
  await checkDirectRuntime(root);
  const identity = await runtime.inspect(files.apk);
  if (identity.package !== game.package) throw new Error('The APK package does not match this library entry. Import it again.');
  if (!identity.activity) throw new Error('The APK has no launch activity.');
  if (!await directSystemReady(paths)) {
    const job = { id: randomUUID(), gameId: game.id, name: game.name, status: 'installing', stage: 'Preparing direct mode' };
    state.data.jobs.unshift(job); await persist();
    try {
      await ensureDirectSystem(root, paths, { update: (stage, progress) => { Object.assign(job, { stage, completed: 0, total: 0, progressUnit: 'bytes' }, progress); changed(); } });
      job.status = 'complete'; job.stage = 'Direct mode ready';
    } catch (error) { job.status = 'failed'; job.error = message(error); throw error; }
    finally { await persist(); }
  }
  const assetList = path.join(paths.data, 'sessions', `${game.package}.assets`);
  await writeAssetList(assetList, files.assets);
  await seedExternalStorage(paths.data, files.external);
  return { ...paths, apk: files.apk, activity: identity.activity, assetList };
}
// Waydroid plays the installed game. The library's APK is what gets installed,
// so a game that was never installed, or was patched or downloaded again since,
// is installed first. The activity comes from that APK.
async function prepareWaydroid(game) {
  if (!game.apk) throw new Error('Download or import the APK first.');
  const problem = resourceProblem(await checkResources({ cli: linuxFiles.cli, host: linuxFiles.host }), ['cli', 'host']);
  if (problem) throw new Error(problem);
  const identity = await runtime.inspect(game.apk);
  if (identity.package !== game.package) throw new Error('The APK package does not match this library entry. Import it again.');
  if (!identity.activity) throw new Error('The APK has no launch activity.');
  if (!game.patched) liveDiagnostics.append('launcher', `${game.package} is not patched with ovrport; Quest games using VrApi need the patched APK.`, { tag: 'game', level: 'W' });
  if (!game.installed || game.waydroidApk !== game.apk) await installGame(game.id);
  return { game: { ...game, activity: identity.activity }, ownsEmulator: false };
}
// The Frame plays the installed game; a game patched or downloaded again since
// is reinstalled first. Through Steam when Steam has loaded its shortcut.
async function prepareFrame(game) {
  if (!game.installed || game.frameApk !== game.apk || !game.frameAppId) await installGame(game.id);
  const record = await runtime.record(game.package);
  if (!record?.appid) throw new Error('The game is not installed for Lepton. Install it again.');
  const steamStarted = await runtime.steam.startedAt();
  const viaSteam = Boolean(steamStarted) && steamStarted > Date.parse(record.installedAt);
  return { game: { ...getGame(game.id) }, ownsEmulator: false, frame: { appid: record.appid, viaSteam } };
}
// The HLE runtime plays the installed container; a game never installed, or patched or
// downloaded again since, is installed first. The HLE runtime implements VrApi
// and OpenXR itself, so the store APK runs as it is: no ovrport patch needed.
// A container found on this computer without an APK in the library plays as it is.
async function prepareHle(game) {
  if (!game.apk && !game.installed) throw new Error('Download or import the APK first.');
  const problem = setup?.status?.hle?.checks?.filter(check => check.required && !check.ok).map(check => check.label);
  if (problem?.length) throw new Error(`The HLE runtime is missing ${problem.join(', ')}. See Settings.`);
  if (game.apk && (!game.installed || game.hleApk !== hleApk(game))) await installGame(game.id);
  // A VR game waits AXRB_RINCAST_WAIT (10 s) for RinCast's streamer and then
  // goes on without a headset; say so now rather than after the wait.
  let notice = null;
  const modules = await runtime.hle.info(game.package).then(info => info.modules || [], () => []);
  // On Windows the headset is the PC's OpenXR runtime's. Without one the game
  // would end, or stay black, without saying why.
  if (windowsHle) {
    const openXr = modules.includes('xr') ? await findOpenXr() : { found: true };
    if (!openXr.found) throw new Error(openXr.detail ? `This is a VR game, and the active OpenXR runtime names a file that is not there: ${openXr.detail}. Set the runtime again in the settings of your headset\u2019s program.` : `This is a VR game. ${OPENXR_HELP}`);
    return { game: { ...getGame(game.id) }, ownsEmulator: false };
  }
  if (modules.includes('xr') && !await rincastListening(hleFiles.socket)) {
    notice = 'RinCast\u2019s streamer is not running: start rincast-streamer from Terminal and connect the headset. The game waits 10 seconds for it.';
    liveDiagnostics.append('launcher', `${game.package}: no RinCast streamer on ${hleFiles.socket}`, { tag: 'game', level: 'W' });
  }
  return { game: { ...getGame(game.id) }, ownsEmulator: false, notice };
}
handler('play', (id, backend = buildProfile.emulatorEnabled ? 'android' : hleHost ? 'hle' : 'direct') => exclusive(async () => {
  const game = getGame(id);
  if (!['android', 'quest-bridge', 'direct', ...(waydroidHost ? ['waydroid'] : []), ...(frameHost ? ['frame'] : []), ...(hleHost ? ['hle'] : [])].includes(backend)) throw new Error('Unknown runtime backend.');
  if (backend === 'android' && !game.installed) throw new Error('Install the game first.');
  if (runtime.child) throw new Error('A game is already running.');
  // Direct mode's compatibility decides which APK it accepts, so it is resolved first.
  const direct = backend === 'direct' ? await prepareDirect(game, compatibilityRuntimeOptions(resolveCompatibility(compatibilityProfiles, game))) : null;
  const bridge = backend === 'quest-bridge' ? await prepareBridge({ root, directory: path.join(state.directory, 'quest-bridge'), sdk: runtime.settings.sdk, game, execute: run, onOutput: runtime.onOutput }) : null;
  const waydroid = backend === 'waydroid' ? await prepareWaydroid(game) : backend === 'frame' ? await prepareFrame(game) : backend === 'hle' ? await prepareHle(game) : null;
  const prepared = waydroid ? waydroid : bridge ? { game: { ...game, versionCode: bridge.versionCode }, ownsEmulator: false }
    : direct ? { game: { ...game, activity: direct.activity }, ownsEmulator: false } : await runtime.prepareLaunch(game);
  let compatibility;
  try {
    compatibility = resolveCompatibility(bridge ? [] : compatibilityProfiles, prepared.game);
    liveDiagnostics.append('launcher', `Launching ${game.package} with ${backend}`, { tag: 'game' });
    const sessionId = randomUUID().slice(0, 8);
    const sessionStartedAt = new Date().toISOString();
    liveDiagnostics.resetPerf();
    liveDiagnostics.append('launcher', `session ${sessionId} started: package=${prepared.game.package}${prepared.game.activity ? ` activity=${prepared.game.activity}` : ''}`, { tag: 'session' });
    runtime.launch(prepared.game, async (code, tail) => {
      liveDiagnostics.append('launcher', `Game process exited (${code ?? 'unknown'}).`, { tag: 'game', level: code ? 'E' : 'I' });
      // Merge the run script's structured record when present; its exit code
      // and flags are authoritative over any transcript text.
      let record = { id: sessionId, backend, package: prepared.game.package, startedAt: sessionStartedAt, endedAt: new Date().toISOString(), exitCode: code ?? null };
      try {
        const parsed = parseSessionRecord(await fs.readFile(sessionRecordPath(), 'utf8'), sessionId);
        // A script that failed early writes nulls; those must not erase the
        // launcher's own start time or package.
        const present = Object.fromEntries(Object.entries(parsed ?? {}).filter(([, value]) => value !== null));
        if (parsed) record = { ...record, ...present, id: sessionId, exitCode: code ?? null };
      } catch { /* No record means an older script or a failed spawn; the fields above still ship. */ }
      sessionRecords.unshift(JSON.stringify(record));
      if (sessionRecords.length > 20) sessionRecords.length = 20;
      const ending = describeSessionEnd(record, code);
      const save = record.pauseSucceeded && record.syncSucceeded ? 'saved' : 'not confirmed';
      liveDiagnostics.append('launcher', `session ${sessionId} ended: ${ending.outcome}; save ${save}`, { tag: 'session', level: code ? 'E' : 'I' });
      if (code) {
        const error = message(new Error(ending.detail || tail || `Game launcher exited with code ${code}.`));
        state.data.jobs.unshift({ id: randomUUID(), gameId: id, name: game.name, status: 'failed', stage: 'Launch', error });
        if (window && !window.isDestroyed()) window.webContents.send('axrb:launch-error', `${game.name}: ${error}`);
      }
      await persist();
    }, compatibilityRuntimeOptions(compatibility), { ownsEmulator: prepared.ownsEmulator, sessionId, bridge, direct, frame: prepared.frame });
  } catch (error) {
    if (prepared.ownsEmulator) await runtime.adb(['emu', 'kill']).catch(cleanupError => liveDiagnostics.append('launcher', `Android shutdown failed: ${message(cleanupError)}`, { tag: 'game', level: 'W' }));
    throw error;
  }
  game.lastPlayed = new Date().toISOString(); await persist();
  return {
    profileLabel: compatibility.status === 'matched' ? compatibility.label : null,
    compatibilityNotice: compatibility.status === 'mismatch' ? `Installed Android build: ${compatibility.summary}` : null,
    notice: waydroid?.notice ?? null,
  };
}));
handler('stop', () => runtime.stop());
// Manual controls alongside the automated boot/shutdown that already happens
// around play, install and uninstall. Reuses the same exclusive() gate those
// share, since a manual boot or shutdown is exactly as disruptive to them.
handler('startAndroid', () => exclusive(() => runtime.ensure()));
handler('debloat', (restore = false) => exclusive(async () => {
  if (typeof restore !== 'boolean') throw new Error('Invalid debloat operation.');
  if (setup && setup.status.phase !== 'ready') throw new Error('Complete runtime setup first.');
  if (runtime.child) throw new Error('Close the game before changing Android apps.');
  await runtime.ensure();
  const debloat = new Debloat(runtime, avdDirectory(runtime.settings), update => {
    if (window && !window.isDestroyed()) window.webContents.send('axrb:debloat-progress', update);
  });
  const preview = await debloat.preview();
  const names = restore ? preview.restore : preview.removable;
  if (!names.length) return { completed: 0, total: 0, failures: [], restore };
  const answer = await dialog.showMessageBox(window, {
    type: 'question', title: restore ? 'Restore Android apps' : 'Debloat Android',
    message: `${restore ? 'Restore' : 'Remove'} ${names.length} optional Android apps?`,
    detail: (restore ? '' : 'Removes apps for the emulator user, including Google Play services. Apps requiring Google services may stop working. App data is retained for restoration; the base system image will not shrink.\n\n') + names.join('\n'),
    buttons: ['Cancel', restore ? 'Restore' : 'Remove'], defaultId: 0, cancelId: 0,
  });
  if (answer.response !== 1) return null;
  return debloat.apply(restore);
}));
handler('stopAndroid', () => exclusive(async () => {
  if (runtime.child) throw new Error('Close the running game before stopping Android.');
  if (!await runtime.online()) return;
  await runtime.adb(['emu', 'kill']);
}));
handler('fpsHud', async enabled => {
  await runtime.setFpsHud(enabled);
  state.data.settings.fpsHud = enabled;
  await persist();
});
// macOS: the window that shows a VR game's picture on the Mac, from the next Play on.
handler('gameplayWindow', async enabled => {
  if (typeof enabled !== 'boolean') throw new Error('Invalid gameplay window setting.');
  state.data.settings.gameplayWindow = enabled;
  await persist();
});
handler('settings', async values => {
  const allowed = ['sdk', 'avd', 'port', 'memoryMB', 'cpuCores', 'textureMode', 'downloadDir', 'ovrportCli', 'diagnosticsEndpoint', 'precomposeProjectionLayers', 'directTranslator', 'directGles'];
  if (!values || typeof values !== 'object') throw new Error('Invalid settings.');
  if (busy || controllers.size || runtime.child) throw new Error('Finish current tasks before changing runtime settings.');
  const settings = { ...state.data.settings };
  for (const key of allowed) if (values[key] !== undefined) settings[key] = values[key];
  if (settings.managedDirectory && (settings.sdk !== state.data.settings.sdk || settings.avd !== state.data.settings.avd)) throw new Error('Managed Android paths cannot be changed here.');
  if (!/^[A-Za-z0-9_-]+$/.test(settings.avd) || !Number.isInteger(settings.port) || settings.port < 5554 || settings.port > 5682 || settings.port % 2 ||
    !Number.isInteger(settings.memoryMB) || settings.memoryMB < 2048 || settings.memoryMB > 16384) throw new Error('Check the Android AVD, even-numbered port, and memory settings.');
  // Six is the Android emulator's own ceiling: it clamps -cores above that and
  // reports the clamped count back, which ensure() would then read as a
  // mismatch and refuse to launch. Never offer a number it will not honour.
  if (!Number.isInteger(settings.cpuCores) || settings.cpuCores < 2 || settings.cpuCores > 6) throw new Error('Choose between 2 and 6 vCPUs.');
  if (typeof settings.precomposeProjectionLayers !== 'boolean') throw new Error('Choose whether to precompose projection layers.');
  if (!['gpu', 'bc7'].includes(settings.textureMode)) throw new Error('Choose a supported texture conversion mode.');
  if (!['dynarmic', 'digitalis'].includes(settings.directTranslator)) throw new Error('Choose Dynarmic or Digitalis as the ARM64 translator.');
  if (typeof settings.directGles !== 'boolean') throw new Error('Choose whether direct mode provides OpenGL ES.');
  for (const key of ['sdk', 'downloadDir']) if (typeof settings[key] !== 'string' || !path.isAbsolute(settings[key])) throw new Error(unixHost ? 'Select absolute paths.' : 'Select absolute Windows paths.');
  portableOutput(portable, settings.downloadDir);
  if (settings.downloadDir !== state.data.settings.downloadDir) outsideProgram(programRoot, settings.downloadDir);
  if (settings.ovrportCli) portableOutput(portable, settings.ovrportCli);
  // Empty keeps the default paste service; anything else must be a self-hosted
  // HTTPS endpoint, so logs cannot be redirected to a plaintext collector.
  if (settings.diagnosticsEndpoint) {
    let endpoint; try { endpoint = new URL(settings.diagnosticsEndpoint); } catch { throw new Error('The diagnostics endpoint must be a full https:// URL.'); }
    if (endpoint.protocol !== 'https:') throw new Error('The diagnostics endpoint must use https://.');
  }
  state.data.settings = settings; runtime.settings = settings; await persist();
});
// Android's own permission dialog is unreachable while the emulator runs
// headless, so the grant is made from here instead.
handler('permissions', async id => {
  const game = getGame(id);
  if (!await runtime.online()) throw new Error('Start Android first: permissions live on the virtual device.');
  return runtime.permissions(game.package);
});
handler('setPermission', async (id, permission, granted) => {
  const game = getGame(id);
  if (!await runtime.online()) throw new Error('Start Android first: permissions live on the virtual device.');
  return runtime.setPermission(game.package, permission, granted);
});
// Resizing rewrites the AVD's disk geometry, so Android has to be stopped and
// its quick-boot snapshot discarded; the emulator then grows the partition on
// the next cold boot.
handler('storage', async storageGB => {
  if (runtime.child) throw new Error('Close the running game before changing Android storage.');
  if (await runtime.online()) throw new Error('Stop Android before changing its storage size.');
  const directory = avdDirectory(runtime.settings), configFile = path.join(directory, 'config.ini');
  let configText;
  try { configText = await fs.readFile(configFile, 'utf8'); }
  catch { throw new Error('That virtual device has no configuration yet. Finish runtime setup first.'); }
  const currentGB = parseStorageGB(configText);
  if (!planStorageChange(currentGB, storageGB)) return { storageGB, previousGB: currentGB, changed: false };
  await fs.writeFile(configFile, withStorageGB(configText, storageGB));
  await fs.rm(path.join(directory, 'snapshots/default_boot'), { recursive: true, force: true });
  const settings = { ...state.data.settings, storageGB };
  state.data.settings = settings; runtime.settings = settings;
  if (setup) setup.status.storageGB = storageGB;
  await persist();
  return { storageGB, previousGB: currentGB, changed: true };
});
handler('storageInfo', async () => {
  const hostDirectory = runtime.settings.managedDirectory || avdDirectory(runtime.settings);
  let hostPath = hostDirectory;
  while (true) {
    try { await fs.stat(hostPath); break; }
    catch (error) {
      if (error.code !== 'ENOENT') throw error;
      const parent = path.dirname(hostPath);
      if (parent === hostPath) throw error;
      hostPath = parent;
    }
  }
  const disk = await fs.statfs(hostPath);
  const totalBytes = Number(disk.blocks) * Number(disk.bsize);
  const freeBytes = Number(disk.bavail) * Number(disk.bsize);
  const host = {
    drive: path.parse(hostDirectory).root || 'Host drive',
    usedBytes: await measureDirectoryBytes(hostDirectory),
    totalBytes,
    freeBytes,
  };
  const android = await runtime.online()
    ? parseAndroidDataUsage(await runtime.adb(['shell', 'df', '-k', '/data'], { timeout: 10000 }))
    : null;
  return { host, android };
});
handler('chooseFolder', async () => {
  const choice = await dialog.showOpenDialog(window, { defaultPath: portable || undefined, properties: ['openDirectory', 'createDirectory'] });
  return choice.canceled ? null : portableOutput(portable, choice.filePaths[0]);
});
handler('chooseCli', async () => { const choice = await dialog.showOpenDialog(window, { defaultPath: portable || undefined, properties: ['openFile'], filters: unixHost ? [{ name: 'ovrport CLI', extensions: ['jar', '*'] }] : [{ name: 'ovrport CLI', extensions: ['exe', 'jar'] }] }); return choice.canceled ? null : portableOutput(portable, choice.filePaths[0]); });
handler('openFolder', async id => { const game = getGame(id); const target = portableOutput(portable, game.apk ? path.dirname(game.apk) : state.data.settings.downloadDir); await fs.mkdir(target, { recursive: true }); const error = await shell.openPath(target); if (error) throw new Error(error); });
handler('openStore', async id => shell.openExternal(id ? `https://www.meta.com/experiences/${appId(id)}/` : 'https://www.meta.com/experiences/'));
// Uploading publishes the logs, so this only ever runs from an explicit click,
// and the bundle is offered for review before it leaves the machine.
async function diagnosticSnapshot({ compact = false } = {}) {
  return collectDiagnostics({
    dataHome: process.env.AXRB_DATA_HOME || path.join(root, 'out'),
    version: app.getVersion(), settings: state.data.settings,
    setupLogs: setup?.status.logs ?? [], hardware: setup?.status.hardware ?? null,
    liveLogs: compact ? liveDiagnostics.text().slice(-40000) : liveDiagnostics.text(),
    adbProcesses: await listAdbProcesses(),
    sessions: sessionRecords,
    perf: liveDiagnostics.perfText(),
  });
}
handler('diagnostics', async ({ upload = false, save = false } = {}) => {
  if (upload) {
    if (!reviewedDiagnostics) throw new Error('Preview the diagnostics report before uploading it.');
    const bundle = reviewedDiagnostics;
    return { bundle, url: await uploadDiagnostics(bundle, { endpoint: state.data.settings.diagnosticsEndpoint || undefined }) };
  }
  const bundle = await diagnosticSnapshot();
  if (save) {
    const result = await dialog.showSaveDialog(window, {
      title: 'Save diagnostics report', defaultPath: path.join(portable ? path.join(portable, 'data/logs') : '.', `AXRB-diagnostics-${new Date().toISOString().replaceAll(':', '-')}.txt`),
      filters: [{ name: 'Text report', extensions: ['txt'] }],
    });
    if (result.canceled || !result.filePath) return { bundle, path: null };
    await fs.writeFile(portableOutput(portable, result.filePath), bundle, 'utf8');
    return { bundle, path: result.filePath };
  }
  reviewedDiagnostics = bundle;
  return { bundle };
});
chatgpt = new ChatGPTAuth(state.directory, safeStorage, url => shell.openExternal(url));
let aiUpdateTimer;
let aiGameId = '';
const aiHarness = new DiagnosticHarness({
  context: () => {
    const game = state.data.games.find(g => g.id === (aiGameId || runtime.game));
    return { emulatorEnabled: buildProfile.emulatorEnabled, sdk: runtime.settings.sdk, port: runtime.settings.port, avd: runtime.settings.avd,
      root, launcher:directory, downloadDir:runtime.settings.downloadDir, avdHome:process.env.ANDROID_AVD_HOME,
      games:state.data.games.map(g=>({name:g.title || g.name || g.package,package:g.package,installed:Boolean(g.installed)})),
      dataHome: process.env.AXRB_DATA_HOME || path.join(root, 'out'), game: game?.id || '', package: game?.package || '',
      title: game?.name || game?.title || '', session: runtime.child?.pid || null, backend: frameHost ? 'frame' : waydroidHost ? 'waydroid' : hleHost ? 'hle' : !buildProfile.emulatorEnabled || runtime.direct ? 'direct' : runtime.bridgeStopEvent ? 'quest-bridge' : 'android-emulator',
      runningGame: runtime.game || '', watchdog: emulatorWatchdog?.snapshot(),
      memoryMB: runtime.settings.memoryMB, cpuCores: runtime.settings.cpuCores, hardware: setup?.status.hardware };
  },
  snapshot: () => diagnosticSnapshot({ compact: true }),
  live: () => `${liveDiagnostics.text()}\n${liveDiagnostics.perfText()}`,
  performance: async (seconds, signal) => {
    if (unixHost) throw new Error('The performance scan is not available in the Linux build.');
    if (windowsHle) throw new Error('The performance scan does not measure the HLE runtime.');
    if (!runtime.child) throw new Error('No running AXRB game. Start the game and keep the headset active before measuring.');
    if (aiGameId && aiGameId !== runtime.game) throw new Error('Selected game is not the running game.');
    const game = state.data.games.find(g => g.id === runtime.game);
    return run('powershell.exe', performanceScanArgs(root, state.data.settings, { emulatorEnabled: buildProfile.emulatorEnabled, seconds, version: app.getVersion(), packageName: game?.package || '' }),
      { timeout: performanceScanTimeout(seconds), signal });
  },
  approveStop: async (reason, signal, assertScope) => {
    if (!runtime.child) return { stopped: false, reason: 'No running game.' };
    if (aiGameId && aiGameId !== runtime.game) throw new Error('Selected game is not the running game.');
    const { response } = await dialog.showMessageBox(window, { type: 'question', title: 'AXRB diagnostic action',
      message: 'Allow the assistant to stop the running game?', detail: `${cleanEvidence(reason)}\n\nUnsaved game progress may be lost.`,
      buttons: ['Keep running', 'Stop game'], defaultId: 0, cancelId: 0, noLink: true, signal });
    signal.throwIfAborted(); assertScope();
    if (response !== 1) return { stopped: false, reason: 'User declined. Do not request this again in this investigation.' };
    await exclusive(() => runtime.stop());
    return { stopped: true };
  },
  approveAdb: async (args, reason, signal, assertScope) => {
    requireEmulator(buildProfile.emulatorEnabled);
    const { response }=await dialog.showMessageBox(window,{type:'question',title:'AXRB assistant',
      message:'Allow this emulator command?',
      detail:`${reason}\n\nTarget: emulator-${runtime.settings.port} (AXRB only)\nArguments: ${JSON.stringify(args)}\n\nThis may modify Android, installed games, files or runtime state.`,
      buttons:['Cancel','Run command'],defaultId:0,cancelId:0,noLink:true,signal});
    signal.throwIfAborted();assertScope();return response===1;
  },
});
aiDiagnostics = new AiDiagnostics(chatgpt, fetch, () => {
  if (aiUpdateTimer) return;
  aiUpdateTimer = setTimeout(() => {
    aiUpdateTimer = null;
    if (window && !window.isDestroyed()) window.webContents.send('axrb:ai-update', aiDiagnostics.status());
  }, 60);
}, aiHarness);
handler('aiStatus', async () => ({ auth: await chatgpt.status(), ...aiDiagnostics.status(),
  games: state.data.games.filter(g => g.package).map(g => ({ id: g.id, name: g.title || g.name || g.package })) }));
let aiAccountOperation = false;
handler('aiAccount', async ({ action, id } = {}) => {
  if (aiAccountOperation || aiDiagnostics.controller) throw new Error('Finish or stop the current AI operation first.');
  aiAccountOperation = true;
  try {
    if (!['login', 'select', 'logout'].includes(action)) throw new Error('Unknown account action.');
    aiDiagnostics.reset(); aiDiagnostics.models = []; aiDiagnostics.limits = null; aiDiagnostics.cacheKey = `axrb-${randomUUID()}`;
    return action === 'login' ? await chatgpt.login(id) : action === 'select' ? await chatgpt.select(id) : await chatgpt.logout();
  } finally { aiAccountOperation = false; }
});
handler('aiModels', async () => {
  if (aiAccountOperation || chatgpt.pending || aiDiagnostics.controller) throw new Error('Finish the current AI operation first.');
  aiAccountOperation = true;
  try { return await aiDiagnostics.catalog(); } finally { aiAccountOperation = false; }
});
handler('aiCollect', async () => {
  const bundle = cleanEvidence(await diagnosticSnapshot({ compact: true }));
  return { evidence: bundle.slice(0, MAX_EVIDENCE), truncated: bundle.length > MAX_EVIDENCE, collectedAt: new Date().toISOString() };
});
handler('aiAnalyze', input => {
  if (aiAccountOperation || chatgpt.pending) throw new Error('Finish ChatGPT sign-in first.');
  if (aiDiagnostics.controller) throw new Error('An analysis is already running.');
  const selected = input?.gameId || '';
  if (selected && !state.data.games.some(g => g.id === selected && g.package)) throw new Error('Select a game from your library.');
  if (aiGameId !== selected) aiDiagnostics.reset();
  aiGameId = selected;
  return aiDiagnostics.analyze(input);
});
handler('aiCancel', () => { chatgpt.cancel(); aiDiagnostics.cancel(); });
handler('aiReset', () => aiDiagnostics.reset());
handler('aiReport', async ({ text, action } = {}) => {
  text = checkedText(text, 180000, 'Report');
  if (action === 'issue') {
    // User reviews the draft in AXRB, then pastes it into GitHub and submits it.
    // No diagnostics are encoded in a URL or published by the launcher.
    clipboard.writeText(text);
    await shell.openExternal('https://github.com/TheReal-Flo/AXRB-BS/issues/new');
    return { copied: true };
  }
  if (action !== 'save') throw new Error('Unknown report action.');
  const result = await dialog.showSaveDialog(window, { title: 'Save bug report', defaultPath: 'AXRB-bug-report.md', filters: [{ name: 'Markdown', extensions: ['md'] }] });
  if (result.canceled || !result.filePath) return { path: null };
  await fs.writeFile(portableOutput(portable, result.filePath), text, 'utf8');
  return { path: result.filePath };
});
// A scan describes a session that is happening, not one that happened: it
// samples the guest's threads and the bridge's timers while they run. The
// renderer only offers it during a session, and this refuses again in case the
// game exited between the click and the call.
handler('performanceScan', async ({ upload = false, seconds = 10 } = {}) => {
  if (unixHost) throw new Error('The performance scan is not available in the Linux build.');
  if (windowsHle) throw new Error('The performance scan does not measure the HLE runtime.');
  if (!runtime.child) throw new Error('Start a game first: the scan samples a running session.');
  const game = state.data.games.find(g => g.id === runtime.game);
  const output = await run('powershell.exe', performanceScanArgs(root, state.data.settings,
    { emulatorEnabled: buildProfile.emulatorEnabled, seconds, version: app.getVersion(), packageName: game?.package || '' }), { timeout: performanceScanTimeout(seconds) });
  // The script removes the same three identifiers itself, so that a report
  // someone runs by hand is safe to send. Running it again here costs nothing
  // and keeps the launcher's guarantee independent of the script's.
  const bundle = redact(output.replaceAll('\r\n', '\n')).trim() + '\n';
  if (!upload) return { bundle };
  return { bundle, url: await uploadDiagnostics(bundle, { endpoint: state.data.settings.diagnosticsEndpoint || undefined, title: 'AXRB performance scan' }) };
});
const uiErrors = [];
if (smoke) window.webContents.on('console-message', details => { if (details.level === 'error') uiErrors.push(details.message); });
await window.loadFile(uiPath);
window.show();
window.focus();
if (updatesItself({ packaged: app.isPackaged, smoke, portable, resources: process.resourcesPath })) {
  launcherUpdates=new LauncherUpdates({updater:electronUpdater.autoUpdater,
    prompt:options=>dialog.showMessageBox(window,options),
    progress:value=>{if(!window.isDestroyed())window.setProgressBar(value);},
    log:text=>liveDiagnostics?.append('launcher',text,{tag:'update'}),
    blocker:()=>updateBlocker({ busy: busy || controllers.size > 0 || setup?.status?.active || aiDiagnostics?.controller, runtime, appFolder: programRoot,
      folders: [setup?.directory, state.data.settings.downloadDir] }),
    install:async()=>{
      installUpdateOnQuit=true;
      try {await requestClose();} finally {if(!quitting)installUpdateOnQuit=false;}
    }});
  setTimeout(()=>{if(!quitting)void launcherUpdates.check();},2000).unref();
}
if (setup) await setup.check();
if (frameHost && setup?.status.phase === 'ready') void runtime.reconcile(state.data.games)
  .then(restored => { if (restored) liveDiagnostics.append('launcher', `Restored ${restored} Steam shortcut(s) that Steam had dropped.`, { tag: 'frame' }); })
  .catch(error => liveDiagnostics.append('launcher', `Steam shortcut check failed: ${message(error)}`, { tag: 'frame', level: 'W' }));
if (smoke) {
  const { uiSmoke } = await import('./tests/ui-smoke.mjs');
  await uiSmoke(window, path.join(root, 'out/launcher/smoke'), publicState, uiErrors);
  const { aiChatSmoke } = await import('./tests/ai-chat-smoke.mjs');
  window.webContents.send('axrb:changed', publicState());
  await aiChatSmoke(window, aiDiagnostics, chatgpt, path.join(root, 'out/launcher/smoke'));
  const { libraryActionsSmoke } = await import(buildProfile.emulatorEnabled ? './tests/library-actions-smoke.mjs' : windowsHle ? './tests/hle-actions-smoke.mjs' : './tests/emulatorless-actions-smoke.mjs');
  await libraryActionsSmoke(window, { state, runtime, dialog, persist, publicState, ovrport });
  const { gameExportSmoke } = await import('./tests/game-export-smoke.mjs');
  await gameExportSmoke(window, { state, runtime, dialog, persist });
  const { gameDownloadSmoke } = await import('./tests/game-download-smoke.mjs');
  await gameDownloadSmoke(window, { state, persist, publicState }, path.join(root, 'out/launcher/smoke'));
  app.quit();
} else { if (!setup || (setup.status.phase === 'ready' && !setup.status.directOnly)) syncInstalled().catch(() => {}); refreshArtwork().catch(() => {}); }
app.on('window-all-closed', () => { for (const controller of controllers.values()) controller.abort(); setup?.cancel(); if (setup?.task) setup.task.finally(() => app.quit()); else app.quit(); });
}
app.whenReady().then(bootstrap).catch(error => { console.error(message(error)); if (!smoke) dialog.showErrorBox('AXRB could not start', message(error)); app.exit(1); });
