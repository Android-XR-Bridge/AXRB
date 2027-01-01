// Steam Frame backend (docs/steam_frame.md): games run in Valve's Lepton
// Android container with SteamVR's OpenXR runtime. A game is installed as a
// folder under ~/Applications/axrb-frame/<package>/ with our launch.sh, and
// added to the Steam library as a non-Steam shortcut.
import { spawn } from 'node:child_process';
import fs from 'node:fs/promises';
import os from 'node:os';
import path from 'node:path';
import { Runtime, run, validPackage } from './runtime.mjs';
import { assetDestination } from './game-files.mjs';
import { inspectApk } from './apk-reader.mjs';
import { injectFiles } from './apk-inject.mjs';
import { PLACEHOLDER_MARKER } from './waydroid.mjs';
import { emptyShortcuts, listShortcuts, parseBinaryVdf, parseTextVdf, removeShortcuts, serializeBinaryVdf, shortcutAppId, shortcutGameId, upsertShortcut, vdfGet } from './steam-vdf.mjs';

export const LEPTON_APP_ID = '3029110';
export const SHORTCUT_TAG = 'AXRB';
export const COMPAT_LAYER = Object.freeze({
  library: 'lib/arm64-v8a/libaxrb_frame_compat.so',
  manifest: 'assets/openxr/1/api_layers/implicit.d/axrb_frame_compat.json',
});
const STEAM_ID_BASE = 76561197960265728n;

// Bundled Frame files: resources/frame/ in a package, out/frame/ in a source
// checkout. AXRB_FRAME_JAVA / AXRB_FRAME_COMPAT override them.
export function frameResources({ packaged = false, resourcesPath = '', root = '', env = process.env } = {}) {
  const base = packaged ? path.join(resourcesPath, 'frame') : path.join(root, 'out/frame');
  const compat = env.AXRB_FRAME_COMPAT || path.join(base, 'frame-compat');
  return {
    java: env.AXRB_FRAME_JAVA || (packaged ? path.join(base, 'java/bin/java') : 'java'),
    compatLibrary: path.join(compat, 'libaxrb_frame_compat.so'),
    compatManifest: path.join(compat, 'axrb_frame_compat.json'),
  };
}

async function usable(file) {
  try {
    const handle = await fs.open(file);
    try {
      const stat = await handle.stat();
      if (!stat.isFile() || !stat.size) return 'missing';
      const { buffer, bytesRead } = await handle.read(Buffer.alloc(512), 0, 512, 0);
      return buffer.subarray(0, bytesRead).toString('latin1').includes(PLACEHOLDER_MARKER) ? 'placeholder' : 'ok';
    } finally { await handle.close(); }
  } catch { return 'missing'; }
}
const exists = file => fs.access(file).then(() => true, () => false);
// Lepton pastes these paths unquoted into shell commands.
export function checkSpaceFree(value, label) {
  if (/\s/.test(value)) throw new Error(`${label} contains a space (${value}). Lepton cannot use paths with spaces.`);
  // (A backslash is a separator only in the Windows test runs.)
  if ((path.sep === '\\' ? /["'`$]/ : /["'`$\\]/).test(value)) throw new Error(`${label} contains a character Lepton's scripts cannot handle (${value}).`);
  return value;
}

// --- Steam ---------------------------------------------------------------------

export class FrameSteam {
  // exec(command, args, options) → stdout; processes() → [{ name, started }]
  // (is Steam running, since when); spawnDetached(command, args) starts
  // without waiting.
  constructor({ home = os.homedir(), env = process.env, exec = run, processes = listProcesses, spawnDetached = detached } = {}) {
    Object.assign(this, { home, env, exec, processes, spawnDetached });
  }
  async root() {
    for (const candidate of [path.join(this.home, '.local/share/Steam'), path.join(this.home, '.steam/steam'), path.join(this.home, '.steam/root')]) {
      if (await exists(path.join(candidate, 'steamapps')) || await exists(path.join(candidate, 'userdata'))) return fs.realpath(candidate).catch(() => candidate);
    }
    return null;
  }
  async libraries(root) {
    const folders = [root];
    try {
      const data = parseTextVdf(await fs.readFile(path.join(root, 'steamapps/libraryfolders.vdf'), 'utf8'));
      for (const entry of Object.values(vdfGet(data, 'libraryfolders') || {})) {
        const folder = vdfGet(entry, 'path');
        if (typeof folder === 'string' && !folders.includes(folder)) folders.push(folder);
      }
    } catch { /* A fresh Steam has only its own library. */ }
    return folders;
  }
  // Lepton's appmanifest (by name, else app id) and its `lepton` executable.
  async lepton(root) {
    if (!root) return { installed: false };
    for (const library of await this.libraries(root)) {
      const steamapps = path.join(library, 'steamapps');
      let names = [];
      try { names = (await fs.readdir(steamapps)).filter(name => /^appmanifest_\d+\.acf$/.test(name)); } catch { continue; }
      const manifests = [];
      for (const name of names) {
        try { const state = vdfGet(parseTextVdf(await fs.readFile(path.join(steamapps, name), 'utf8')), 'AppState'); if (state) manifests.push(state); } catch {}
      }
      const state = manifests.find(item => vdfGet(item, 'name') === 'Lepton') || manifests.find(item => String(vdfGet(item, 'appid')) === LEPTON_APP_ID);
      if (!state) continue;
      const directory = path.join(steamapps, 'common', String(vdfGet(state, 'installdir') || 'Lepton'));
      const executable = path.join(directory, 'lepton');
      const found = await exists(executable);
      return { installed: found, appid: String(vdfGet(state, 'appid') || ''), directory, executable: found ? executable : '',
        detail: found ? '' : `Lepton's app folder has no lepton executable (${directory}).` };
    }
    return { installed: false };
  }
  async accounts(root) {
    if (!root) return [];
    const accounts = new Map();
    try {
      const users = vdfGet(parseTextVdf(await fs.readFile(path.join(root, 'config/loginusers.vdf'), 'utf8')), 'users') || {};
      for (const [steamId, user] of Object.entries(users)) {
        if (!/^\d+$/.test(steamId)) continue;
        const id = String(BigInt(steamId) - STEAM_ID_BASE);
        accounts.set(id, { id, name: vdfGet(user, 'PersonaName') || vdfGet(user, 'AccountName') || id, mostRecent: vdfGet(user, 'MostRecent') === '1' });
      }
    } catch { /* No login file: only userdata folders. */ }
    try {
      for (const name of await fs.readdir(path.join(root, 'userdata'))) if (/^\d+$/.test(name) && name !== '0' && !accounts.has(name)) accounts.set(name, { id: name, name, mostRecent: false });
    } catch {}
    return [...accounts.values()].sort((a, b) => Number(b.mostRecent) - Number(a.mostRecent));
  }
  async running() { return Boolean(await this.startedAt()); }
  // When the running Steam client started (ms), or 0: a shortcut written
  // before then is in the library Steam has loaded.
  async startedAt() {
    try {
      const times = (await this.processes()).filter(item => item.name === 'steam').map(item => Number(item.started) || 1);
      return times.length ? Math.min(...times) : 0;
    } catch { return 0; }
  }
  shortcutsFile(root, account) {
    if (!/^\d+$/.test(String(account))) throw new Error('Choose a Steam account in Settings.');
    return path.join(root, 'userdata', String(account), 'config/shortcuts.vdf');
  }
  async readShortcuts(file) {
    try { return parseBinaryVdf(await fs.readFile(file)); }
    catch (error) { if (error.code === 'ENOENT') return emptyShortcuts(); throw error; }
  }
  // Writes through a temporary file and keeps a backup of the previous one, so
  // an interrupted write never leaves a damaged shortcuts.vdf.
  async writeShortcuts(file, vdf) {
    const bytes = serializeBinaryVdf(vdf);
    parseBinaryVdf(bytes);
    await fs.mkdir(path.dirname(file), { recursive: true });
    if (await exists(file)) {
      await fs.copyFile(file, `${file}.axrb-backup`);
    }
    const partial = `${file}.axrb-${process.pid}`;
    await fs.writeFile(partial, bytes);
    await fs.rename(partial, file);
  }
  // Steam keeps its own copy and writes it on exit; restart it so it reads ours.
  async restart({ timeout = 60000 } = {}) {
    if (await this.running()) {
      await this.exec('steam', ['-shutdown'], { timeout: 30000 }).catch(() => {});
      const deadline = Date.now() + timeout;
      while (await this.running()) {
        if (Date.now() > deadline) throw new Error('Steam did not shut down. Close it, then start it again.');
        await new Promise(resolve => setTimeout(resolve, 500));
      }
    }
    this.spawnDetached('steam', []);
  }
  open(url) { this.spawnDetached('steam', [url]); }
}
export async function listProcesses() {
  const found = [];
  for (const entry of await fs.readdir('/proc').catch(() => [])) {
    if (!/^\d+$/.test(entry)) continue;
    try {
      const name = (await fs.readFile(`/proc/${entry}/comm`, 'utf8')).trim();
      // A /proc/<pid> directory is created when the process starts.
      found.push({ name, started: (await fs.stat(`/proc/${entry}`)).ctimeMs });
    } catch {}
  }
  return found;
}
function detached(command, args) {
  const child = spawn(command, args, { detached: true, stdio: 'ignore' });
  child.on('error', () => {});
  child.unref();
}

// --- install layout --------------------------------------------------------------

export function installPaths(home, packageName) {
  const directory = path.join(home, 'Applications/axrb-frame', validPackage(packageName));
  return { directory, launch: path.join(directory, 'launch.sh'), app: path.join(directory, 'lepton-app'), apk: path.join(directory, 'lepton-app/game.apk'),
    obb: path.join(directory, 'lepton-app/obb'), data: path.join(directory, 'lepton-data'), shaders: path.join(directory, 'lepton-shaders'),
    artwork: path.join(directory, 'artwork'), record: path.join(directory, 'axrb-frame.json') };
}
export const containerName = appid => `lepton-steamlaunch-${appid >>> 0}`;

// The shortcut target. Steam runs it; so can AXRB directly.
export function launchScript({ title, appid, lepton, paths }) {
  const quote = value => `'${String(value).replaceAll("'", "'\\''")}'`;
  return `#!/bin/sh
# Generated by AXRB-Emulatorless: runs ${String(title).replace(/[\r\n]/g, ' ')} in Lepton.
# Reinstall the game from AXRB to regenerate this file.
SteamAppId=${appid >>> 0}
STEAM_COMPAT_INSTALL_PATH=${quote(paths.app)}
STEAM_COMPAT_DATA_PATH=${quote(paths.data)}
STEAM_COMPAT_SHADER_PATH=${quote(paths.shaders)}
STEAM_COMPAT_LIBRARY_PATHS=${quote(paths.directory)}
XDG_RUNTIME_DIR=\${XDG_RUNTIME_DIR:-/run/user/$(id -u)}
DBUS_SESSION_BUS_ADDRESS=\${DBUS_SESSION_BUS_ADDRESS:-unix:path=$XDG_RUNTIME_DIR/bus}
export SteamAppId STEAM_COMPAT_INSTALL_PATH STEAM_COMPAT_DATA_PATH STEAM_COMPAT_SHADER_PATH STEAM_COMPAT_LIBRARY_PATHS XDG_RUNTIME_DIR DBUS_SESSION_BUS_ADDRESS
log=${quote(path.join(paths.directory, 'launch.log'))}
container=${containerName(appid)}
stop_container() { podman kill "$container" >/dev/null 2>&1 || true; }
trap 'stop_container; exit 130' INT
trap 'stop_container; exit 143' TERM
echo "$(date '+%Y-%m-%d %H:%M:%S') starting $container" >>"$log"
${quote(lepton)} start >>"$log" 2>&1 &
child=$!
wait "$child"
status=$?
echo "$(date '+%Y-%m-%d %H:%M:%S') lepton exited with $status" >>"$log"
stop_container
exit "$status"
`;
}

// Content files Lepton reads from lepton-app/obb/; files for the app's own
// storage (Android/data) have no place there.
export function frameObbFiles(game) {
  const obb = [], skipped = [];
  for (const file of (game.files || []).filter(file => !['apk', 'split'].includes(file.kind))) {
    const destination = file.destination || `Android/obb/${game.package}/${path.basename(file.name || file.path)}`;
    assetDestination(game.package, destination);
    const prefix = `Android/obb/${game.package}/`;
    if (destination.startsWith(prefix)) obb.push({ host: file.path, relative: destination.slice(prefix.length) });
    else skipped.push(destination);
  }
  return { obb, skipped };
}
async function linkOrCopy(source, target) {
  await fs.rm(target, { force: true });
  try { await fs.link(source, target); } catch { await fs.copyFile(source, target); }
}

// Library images for the shortcut: data: URLs and the Meta CDN.
const artworkHosts = ['oculuscdn.com', 'fbcdn.net', 'oculus.com', 'meta.com'];
export async function imageBytes(value, request = fetch) {
  if (!value) return null;
  const data = /^data:image\/(png|jpeg|jpg|webp);base64,(.+)$/.exec(value);
  if (data) return { bytes: Buffer.from(data[2], 'base64'), extension: data[1] === 'jpeg' ? 'jpg' : data[1] };
  let url;
  try { url = new URL(value); } catch { return null; }
  if (url.protocol !== 'https:' || !artworkHosts.some(host => url.hostname === host || url.hostname.endsWith(`.${host}`))) return null;
  const response = await request(url, { signal: AbortSignal.timeout(30000) });
  if (!response.ok) return null;
  const bytes = Buffer.from(await response.arrayBuffer());
  const extension = bytes.subarray(0, 4).equals(Buffer.from([0x89, 0x50, 0x4e, 0x47])) ? 'png' : bytes[0] === 0xff && bytes[1] === 0xd8 ? 'jpg' : null;
  return extension ? { bytes, extension } : null;
}

// --- runtime ----------------------------------------------------------------------

export class FrameRuntime extends Runtime {
  constructor(root, settings, onOutput = () => {}, { steam = new FrameSteam(), resources, home = os.homedir(), exec = run, spawnProcess = spawn, request = fetch, pollInterval = 2000 } = {}) {
    super(root, settings, onOutput, { emulatorEnabled: false });
    Object.assign(this, { steam, resources, home, exec, spawnProcess, request, pollInterval });
    this.frameAppId = null;
  }
  // The bundled aapt2 is x86_64; the Frame reads APKs itself.
  async inspect(apk, { allowSplit = false } = {}) {
    const data = await inspectApk(apk, { allowSplit });
    validPackage(data.package);
    return { ...data, apk: path.resolve(apk), source: 'local', id: `local:${data.package}` };
  }
  async installed() { return null; }
  async compatLayer() {
    const [library, manifest] = await Promise.all([usable(this.resources.compatLibrary), usable(this.resources.compatManifest)]);
    return { present: library === 'ok' && manifest === 'ok', library, manifest };
  }
  // Writes the compatibility layer into a copy of the APK, for OVRPort.
  async injectCompatLayer(input, output) {
    const layer = await this.compatLayer();
    if (!layer.present) throw new Error(`This build has no Steam Frame OpenXR compatibility layer (${layer.library === 'placeholder' ? 'placeholder' : 'missing'}). Install a build that includes runtime/frame-compat.`);
    await injectFiles(input, output, [
      { name: COMPAT_LAYER.library, data: await fs.readFile(this.resources.compatLibrary), align: 4096 },
      { name: COMPAT_LAYER.manifest, data: await fs.readFile(this.resources.compatManifest) },
    ]);
  }
  async environment() {
    const root = await this.steam.root();
    const [lepton, accounts, running] = await Promise.all([this.steam.lepton(root), this.steam.accounts(root), this.steam.running()]);
    return { root, lepton, accounts, running };
  }
  account(accounts) {
    const chosen = this.settings.frameAccount;
    const account = accounts.find(item => item.id === chosen) || accounts[0];
    if (!account) throw new Error('No Steam account was found. Sign in to Steam once, then try again.');
    return account;
  }
  // Stages the game for Lepton and adds its Steam shortcut. Returns
  // { appid, shortcut, steamRunning }: a running Steam must restart to show it.
  async install(game, update = () => {}) {
    validPackage(game.package);
    if (this.child) throw new Error('Close the running game before installing.');
    if (!game.apk || !await exists(game.apk)) throw new Error('Download or import the APK first.');
    if ((game.files || []).some(file => file.kind === 'split'))
      throw new Error('Lepton runs a single APK, and this game is split into several. Use a build of the game as one APK (Meta store downloads are).');
    if (!game.framePatched) throw new Error('Patch the game for the Steam Frame first.');
    const identity = await this.inspect(game.apk);
    if (identity.package !== game.package) throw new Error('The APK package does not match this library entry. Import it again.');
    if (identity.nativeAbis.length && !identity.nativeAbis.includes('arm64-v8a')) throw new Error('This APK has no arm64-v8a native code, which Lepton requires.');
    const { root, lepton, accounts } = await this.environment();
    if (!lepton.installed) throw new Error('Install Lepton from Steam first.');
    const account = this.account(accounts);
    const paths = installPaths(this.home, game.package);
    checkSpaceFree(paths.directory, 'The install folder');
    checkSpaceFree(lepton.executable, 'Lepton\'s folder');
    const title = String(game.name || identity.name || game.package).replace(/[\r\n\0]/g, ' ').trim() || game.package;
    const exe = `"${paths.launch}"`;
    const appid = shortcutAppId(exe, title);
    update('Copying the game for Lepton');
    for (const directory of [paths.app, paths.obb, paths.data, paths.shaders, paths.artwork]) await fs.mkdir(directory, { recursive: true });
    await linkOrCopy(game.apk, paths.apk);
    const { obb, skipped } = frameObbFiles(game);
    await fs.rm(paths.obb, { recursive: true, force: true });
    await fs.mkdir(paths.obb, { recursive: true });
    for (const file of obb) {
      if (!await exists(file.host)) throw new Error(`Content file is missing: ${file.host}. Download the game again.`);
      const target = path.join(paths.obb, ...file.relative.split('/'));
      await fs.mkdir(path.dirname(target), { recursive: true });
      await linkOrCopy(file.host, target);
    }
    if (skipped.length) this.onOutput(`Steam Frame install skips ${skipped.length} app-storage file(s): ${skipped.join(', ')}.\n`, { tag: 'frame', level: 'W' });
    await fs.writeFile(paths.launch, launchScript({ title, appid, lepton: lepton.executable, paths }), { mode: 0o755 });
    await fs.chmod(paths.launch, 0o755);
    update('Adding the game to Steam');
    const icon = await this.writeArtwork(game, identity, paths, root, account.id, appid);
    const file = this.steam.shortcutsFile(root, account.id);
    const vdf = await this.steam.readShortcuts(file);
    // A changed title gives a new app id; the old entry is replaced.
    removeShortcuts(vdf, item => item.exe === exe && item.appid !== appid);
    upsertShortcut(vdf, { appid, appName: title, exe, startDir: `"${paths.directory}"`, icon, tags: [SHORTCUT_TAG] });
    await this.steam.writeShortcuts(file, vdf);
    const record = { package: game.package, appid, gameid: shortcutGameId(appid), account: account.id, title, exe, installedAt: new Date().toISOString() };
    await fs.writeFile(paths.record, JSON.stringify(record, null, 2));
    return { ...record, steamRunning: await this.steam.running() };
  }
  // Library cover (horizontal capsule and hero) and the APK icon.
  async writeArtwork(game, identity, paths, root, account, appid) {
    const grid = path.join(root, 'userdata', account, 'config/grid');
    let icon = '';
    try {
      const cover = await imageBytes(game.image, this.request).catch(() => null);
      const apkIcon = await imageBytes(identity.image, this.request);
      if (cover || apkIcon) await fs.mkdir(grid, { recursive: true });
      if (cover) {
        await fs.writeFile(path.join(paths.artwork, `cover.${cover.extension}`), cover.bytes);
        // The cover is landscape: the wide capsule and the hero, not the portrait.
        for (const suffix of ['', '_hero']) await fs.writeFile(path.join(grid, `${appid}${suffix}.${cover.extension}`), cover.bytes);
      }
      if (apkIcon) {
        icon = path.join(paths.artwork, `icon.${apkIcon.extension}`);
        await fs.writeFile(icon, apkIcon.bytes);
        await fs.writeFile(path.join(grid, `${appid}_icon.${apkIcon.extension}`), apkIcon.bytes);
      }
    } catch (error) { this.onOutput(`Steam artwork was not written: ${error.message}\n`, { tag: 'frame', level: 'W' }); }
    return icon;
  }
  // Steam writes its own copy of shortcuts.vdf when it exits, which drops a
  // shortcut added while it ran. While Steam is closed, put ours back.
  async reconcile(games) {
    if (await this.steam.running()) return 0;
    const root = await this.steam.root();
    if (!root) return 0;
    let restored = 0;
    for (const game of games) {
      if (!game.package || !game.installed) continue;
      const record = await this.record(game.package);
      if (!record?.account) continue;
      const file = this.steam.shortcutsFile(root, record.account);
      const vdf = await this.steam.readShortcuts(file);
      if (listShortcuts(vdf).some(item => item.appid === record.appid)) continue;
      const paths = installPaths(this.home, game.package);
      const icon = (await fs.readdir(paths.artwork).catch(() => [])).find(name => name.startsWith('icon.'));
      upsertShortcut(vdf, { appid: record.appid, appName: record.title, exe: record.exe, startDir: `"${paths.directory}"`, icon: icon ? path.join(paths.artwork, icon) : '', tags: [SHORTCUT_TAG] });
      await this.steam.writeShortcuts(file, vdf);
      restored++;
    }
    return restored;
  }
  async record(packageName) {
    try { return JSON.parse(await fs.readFile(installPaths(this.home, packageName).record, 'utf8')); } catch { return null; }
  }
  async uninstall(game, update = () => {}, { keepSaves = true } = {}) {
    validPackage(game.package);
    if (this.child) throw new Error('Close the running game before uninstalling.');
    const paths = installPaths(this.home, game.package);
    const record = await this.record(game.package);
    update('Removing the Steam shortcut');
    const root = await this.steam.root();
    if (root) {
      const accounts = record?.account ? [{ id: record.account }] : await this.steam.accounts(root);
      for (const account of accounts) {
        const file = this.steam.shortcutsFile(root, account.id);
        if (!await exists(file)) continue;
        const vdf = await this.steam.readShortcuts(file);
        if (removeShortcuts(vdf, item => item.exe === `"${paths.launch}"` && item.tags.includes(SHORTCUT_TAG))) await this.steam.writeShortcuts(file, vdf);
        if (record?.appid) for (const suffix of ['', '_hero', 'p', '_icon']) for (const extension of ['png', 'jpg', 'webp'])
          await fs.rm(path.join(root, 'userdata', account.id, 'config/grid', `${record.appid}${suffix}.${extension}`), { force: true });
      }
    }
    update('Removing game files');
    if (record?.appid) await this.exec('podman', ['rm', '-f', containerName(record.appid)], { timeout: 60000 }).catch(() => {});
    if (keepSaves) {
      for (const entry of await fs.readdir(paths.directory).catch(() => [])) if (entry !== 'lepton-data') await fs.rm(path.join(paths.directory, entry), { recursive: true, force: true });
    } else await fs.rm(paths.directory, { recursive: true, force: true });
    return { steamRunning: await this.steam.running() };
  }
  async containerRunning(appid) {
    const output = await this.exec('podman', ['ps', '--filter', `name=^${containerName(appid)}$`, '--format', '{{.Names}}'], { timeout: 15000 });
    return output.split(/\r?\n/).some(line => line.trim() === containerName(appid));
  }
  // Through Steam when the shortcut is in the library Steam has loaded (it
  // then owns the session, overlay and play time), else launch.sh directly.
  // Either way the game is tracked by its Lepton container.
  launch(game, onExit, _compatibility = {}, options = {}) {
    if (this.child) throw new Error('A game is already running.');
    validPackage(game.package);
    const { appid, viaSteam } = options.frame || {};
    if (!appid) throw new Error('Install the game for the Steam Frame first.');
    const paths = installPaths(this.home, game.package);
    let child, finished = false, seen = false, timer = null;
    const started = Date.now();
    const end = (code, detail = '') => {
      if (finished) return;
      finished = true; clearInterval(timer);
      this.child = null; this.game = null; this.frameAppId = null;
      onExit(code, detail);
    };
    if (viaSteam) {
      this.steam.open(`steam://rungameid/${shortcutGameId(appid)}`);
      child = { pid: null, frame: 'steam', kill: () => {} };
    } else {
      child = this.spawnProcess(paths.launch, [], { cwd: paths.directory, stdio: 'ignore', env: process.env });
      child.on('error', error => end(1, `Could not start launch.sh: ${error.message}`));
      child.on('exit', code => { if (!seen) end(code ?? 1, code ? `launch.sh exited with code ${code}. See ${path.join(paths.directory, 'launch.log')}.` : ''); });
    }
    this.child = child; this.game = game.id; this.frameAppId = appid;
    timer = setInterval(async () => {
      if (finished) return;
      let up;
      try { up = await this.containerRunning(appid); } catch (error) { this.onOutput(`podman ps failed: ${error.message}\n`, { tag: 'frame', level: 'W' }); return; }
      if (up) seen = true;
      else if (seen) end(0, '');
      else if (Date.now() - started > 180000) end(1, `Lepton did not start the game within 3 minutes. See ${path.join(paths.directory, 'launch.log')}.`);
    }, this.pollInterval);
  }
  async stop() {
    const child = this.child, appid = this.frameAppId;
    if (!child || !appid) return;
    await this.exec('podman', ['kill', containerName(appid)], { timeout: 30000 }).catch(error => this.onOutput(`podman kill failed: ${error.message}\n`, { tag: 'frame', level: 'W' }));
    if (child.frame !== 'steam' && child.exitCode === null) child.kill('SIGTERM');
  }
  async setFpsHud(enabled) {
    if (typeof enabled !== 'boolean') throw new Error('Invalid FPS HUD setting.');
    this.settings.fpsHud = enabled;
  }
}

// OVRPort patch arguments for the Frame: Lepton launches only a MAIN/LAUNCHER
// activity, so patch_launcher_entry is always applied. Without an explicit
// --patches list OVRPort applies its recommended set, which includes it.
export function withLauncherEntry(args) {
  const named = value => value.split(';').some(item => item.split('=')[0] === 'patch_launcher_entry');
  const patches = args.findIndex(arg => arg.startsWith('--patches='));
  const extra = args.findIndex(arg => arg.startsWith('--extra-patches='));
  if (patches >= 0 && named(args[patches].slice(10))) return args;
  if (extra >= 0 && named(args[extra].slice(16))) return args;
  if (patches < 0) return args;
  return args.map((arg, index) => index === patches ? `${arg};patch_launcher_entry` : arg);
}

// --- setup -------------------------------------------------------------------------

export class FrameSetup {
  constructor({ directory, runtime, select, save, changed, portableRoot, java, recommendedDirectory = directory,
    recommendedDownloadDirectory = runtime?.settings?.downloadDir, exec = run }) {
    Object.assign(this, { directory, runtime, select, save, changed, portableRoot, java, exec });
    this.status = { backend: 'frame', phase: 'checking', directory, recommendedDirectory, recommendedDownloadDirectory,
      downloadDirectory: runtime?.settings?.downloadDir || recommendedDownloadDirectory, frame: null, emulatorDisabled: true, active: false };
  }
  environment() { process.env.AXRB_DATA_HOME = path.join(this.directory, 'output'); }
  async inspect() { return { ready: await exists(path.join(this.directory, 'frame-setup.json')) }; }
  // java -version reports on stderr.
  javaVersion() {
    return new Promise(resolve => {
      let output = '';
      let child;
      try { child = spawn(this.java, ['-version'], { stdio: ['ignore', 'pipe', 'pipe'], windowsHide: true }); } catch { resolve(''); return; }
      const timer = setTimeout(() => child.kill(), 30000);
      child.stdout.on('data', text => { output += text; });
      child.stderr.on('data', text => { output += text; });
      child.on('error', () => { clearTimeout(timer); resolve(''); });
      child.on('close', () => { clearTimeout(timer); resolve(/version "([^"]+)"/.exec(output)?.[1] || ''); });
    });
  }
  async inspectFrame() {
    const { root, lepton, accounts, running } = await this.runtime.environment();
    const install = path.join(this.runtime.home, 'Applications');
    let freeBytes = null;
    try { let probe = install; while (!await exists(probe)) probe = path.dirname(probe); const disk = await fs.statfs(probe); freeBytes = Number(disk.bavail) * Number(disk.bsize); } catch {}
    return { steamRoot: root || '', steamRunning: running, lepton, accounts, account: this.runtime.settings.frameAccount || accounts[0]?.id || '',
      compat: await this.runtime.compatLayer(), java: await this.javaVersion(), installRoot: path.join(install, 'axrb-frame'), freeBytes };
  }
  async check() {
    const frame = await this.inspectFrame();
    const phase = !frame.steamRoot ? 'steam-missing' : !frame.lepton.installed ? 'lepton-missing' : await (await this.inspect()).ready ? 'ready' : 'install';
    this.status = { ...this.status, frame, phase, directory: this.directory };
    this.changed();
    return this.status;
  }
  installLepton() { this.runtime.steam.open(`steam://install/${LEPTON_APP_ID}`); }
  async start({ runtimeDirectory, downloadDirectory, account } = {}) {
    const selected = runtimeDirectory ?? this.directory, downloads = downloadDirectory ?? this.status.downloadDirectory;
    for (const [label, value] of [['runtime data', selected], ['game downloads', downloads]])
      if (typeof value !== 'string' || !path.isAbsolute(value) || /[\r\n\0]/.test(value)) throw new Error(`Choose an absolute ${label} folder.`);
    const frame = await this.inspectFrame();
    if (!frame.lepton.installed) throw new Error('Install Lepton from Steam first.');
    if (account !== undefined && !frame.accounts.some(item => item.id === account)) throw new Error('Choose one of the Steam accounts on this device.');
    await fs.mkdir(selected, { recursive: true });
    await fs.mkdir(downloads, { recursive: true });
    await this.select(selected);
    await fs.writeFile(path.join(selected, 'frame-setup.json'), JSON.stringify({ setupAt: new Date().toISOString() }));
    this.directory = selected;
    this.environment();
    const previous = { ...this.runtime.settings };
    this.runtime.settings.downloadDir = downloads;
    if (account || frame.accounts[0]) this.runtime.settings.frameAccount = account || frame.accounts[0].id;
    try { await this.save(selected, new Set()); }
    catch (error) { Object.assign(this.runtime.settings, previous); throw error; }
    this.status.downloadDirectory = downloads;
    return this.check();
  }
  skipEmulator(options) { return this.start(options); }
  cancel() {}
}
