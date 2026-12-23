// macOS game runtime: AXRB's HLE runtime (axrb-hle), driven through
// axrb-container (docs/windows_container.md, docs/macos_build.md). There is no
// emulator, no Android image and no ART: a game is installed into a container
// of its own, and Play runs `axrb-container run <name>`, which returns when the
// game ends, with the game's exit code. Quest games reach the headset through
// RinCast's streamer on the same Mac (AXRB_XR_BACKEND=rincast, the default).
import { spawn } from 'node:child_process';
import { constants } from 'node:fs';
import fs from 'node:fs/promises';
import os from 'node:os';
import path from 'node:path';
import { Runtime, run, validPackage } from './runtime.mjs';
import { assetDestination } from './game-files.mjs';
import { safeName } from './download.mjs';
import { seedExternalStorage } from './direct.mjs';
import { buildProfile } from './build-profile.mjs';
import { pythonCommand } from './platform.mjs';

const QUICK_TIMEOUT = 60 * 1000;
// install copies the APK and its expansion files, which can be gigabytes.
const INSTALL_TIMEOUT = 30 * 60 * 1000;
// stop waits up to 30 s for the app (container_tool.cpp); allow a little more.
const STOP_TIMEOUT = 40 * 1000;
export const RINCAST_SOCKET = '/tmp/rincast-axrb-bridge.sock';

// Where the HLE build is. A packaged launcher carries it in resources/hle; a
// source checkout uses the CMake preset's output (build/macos). AXRB_HLE_BIN
// points at another build's bin folder, for testing.
export function hleResources({ packaged = false, resourcesPath = '', root = '', env = process.env, home = os.homedir() } = {}) {
  const bin = env.AXRB_HLE_BIN || (packaged ? path.join(resourcesPath, 'hle', 'bin') : path.join(root, 'build', 'macos', 'bin'));
  return {
    bin,
    container: path.join(bin, 'axrb-container'),
    runtime: path.join(bin, 'axrb-hle'),
    // axrb-container's own default (container_host_posix.cpp).
    containers: env.AXRB_CONTAINERS || path.join(home, 'Library', 'Application Support', 'AXRB', 'containers'),
    sdk: env.ANDROID_HOME || env.ANDROID_SDK_ROOT || path.join(home, 'Library', 'Android', 'sdk'),
    socket: env.RINCAST_BRIDGE_SOCKET || RINCAST_SOCKET,
  };
}

const isFile = async file => { try { return (await fs.stat(file)).isFile(); } catch { return false; } };
const firstFile = async files => { for (const file of files) if (file && await isFile(file)) return file; return ''; };

// The runtime's own search orders (docs/macos_build.md), so setup reports what
// the runtime will find rather than guessing.
export async function findJdk({ env = process.env, home = os.homedir(), roots } = {}) {
  const usable = async directory => directory && await isFile(path.join(directory, 'lib', 'server', 'libjvm.dylib')) && await isFile(path.join(directory, 'bin', 'java'));
  for (const name of ['AXRB_JDK', 'JAVA_HOME']) if (await usable(env[name])) return env[name];
  for (const [parent, below] of roots ?? [['/Library/Java/JavaVirtualMachines', 'Contents/Home'], [path.join(home, 'Library/Java/JavaVirtualMachines'), 'Contents/Home'],
    ['/opt/homebrew/opt', 'libexec/openjdk.jdk/Contents/Home'], ['/usr/local/opt', 'libexec/openjdk.jdk/Contents/Home']]) {
    const entries = (await fs.readdir(parent).catch(() => [])).filter(name => name.includes('21')).sort().reverse();
    for (const name of entries) if (await usable(path.join(parent, name, below))) return path.join(parent, name, below);
  }
  return '';
}
export function findVulkan({ bin, sdk, env = process.env }) {
  const places = [bin, path.join(bin, '..', 'Frameworks'), env.VULKAN_SDK && path.join(env.VULKAN_SDK, 'lib'), '/opt/homebrew/lib', '/usr/local/lib', path.join(sdk, 'emulator', 'lib64', 'vulkan')].filter(Boolean);
  return firstFile([env.AXRB_VULKAN_LIBRARY, ...places.map(p => path.join(p, 'libMoltenVK.dylib')), ...places.map(p => path.join(p, 'libvulkan.1.dylib'))]);
}
export async function findAngle({ bin, sdk, env = process.env }) {
  for (const directory of [env.AXRB_ANGLE_DIR, path.join(bin, 'angle'), path.join(sdk, 'emulator', 'lib64', 'gles_angle')].filter(Boolean)) {
    if (await isFile(path.join(directory, 'libEGL.dylib')) && await isFile(path.join(directory, 'libGLESv2.dylib'))) return directory;
  }
  return '';
}
// axrb-container finds framework/ and guest/ beside its folder or one up.
export async function findRuntimeFiles(bin) {
  const pick = async relative => firstFile([path.join(bin, ...relative), path.join(bin, '..', ...relative)]);
  return { framework: await pick(['framework', 'framework.jar']), guest: await pick(['guest', 'lib64', 'libaxrb_libc.so']) };
}
export async function rincastListening(socket) {
  try { return (await fs.stat(socket)).isSocket(); } catch { return false; }
}

// A value that must never be read as an option of the tool.
function checkedPath(value, label) {
  const text = String(value ?? '');
  if (!path.isAbsolute(text) || /[\0\r\n]/.test(text)) throw new Error(`Invalid ${label}.`);
  return text;
}

export class HleCli {
  // container/containers/env are injectable so tests can run a fake tool.
  constructor({ container, containers, env = process.env, onOutput = () => {} } = {}) {
    Object.assign(this, { container, containers, env, onOutput });
  }
  args(args) { return [...(this.containers ? ['--root', this.containers] : []), ...args]; }
  call(args, { timeout = QUICK_TIMEOUT, onOutput = this.onOutput, signal } = {}) {
    return run(this.container, this.args(args), { timeout, onOutput, signal, env: this.env, timeoutMessage: `axrb-container ${args[0]} did not finish in time.` });
  }
  async json(args, options) {
    const output = await this.call([...args, '--json'], options);
    try { return JSON.parse(output.slice(output.search(/[[{]/))); }
    catch { throw new Error(`axrb-container ${args[0]} printed no JSON.`); }
  }
  list(options) { return this.json(['list'], options); }
  info(what, options) { return this.json(['info', what], options); }
  install({ apk, obbDir }, options = {}) {
    const args = ['install', checkedPath(apk, 'APK path')];
    if (obbDir) args.push('--obb', checkedPath(obbDir, 'OBB folder'));
    return this.call(args, { timeout: INSTALL_TIMEOUT, ...options });
  }
  uninstall(name, options) { return this.call(['uninstall', validPackage(name)], options); }
  stop(name, options = {}) { return this.call(['stop', validPackage(name)], { timeout: STOP_TIMEOUT, ...options }); }
  // A session: `run` stays until the game ends. The game's window and the
  // headset belong to it; the launcher only follows its output and exit.
  start(name, { env = {} } = {}) {
    return spawn(this.container, this.args(['run', validPackage(name)]), { stdio: ['ignore', 'pipe', 'pipe'], env: { ...this.env, ...env } });
  }
}

// Expansion files of the game, for `install --obb DIR`: the folder becomes the
// app's Android/obb/<package>. Files for Android/data are the game's to change,
// so they are seeded into its storage instead (seedExternalStorage).
export function hleGameFiles(game) {
  const obb = [], external = [];
  for (const file of (game.files || []).filter(file => !['apk', 'split'].includes(file.kind))) {
    const guest = file.destination || `Android/obb/${game.package}/${safeName(path.basename(file.name || file.path))}`;
    assetDestination(game.package, guest);
    if (guest.startsWith('Android/data/')) external.push({ guest, host: file.path });
    else obb.push({ name: guest.slice(`Android/obb/${game.package}/`.length), host: file.path });
  }
  return { obb, external };
}

// Runtime for the macOS build. Everything the base class does through the
// emulator's ADB goes through axrb-container, and the emulator backend stays
// disabled exactly as in the Windows build.
export class HleRuntime extends Runtime {
  constructor(root, settings, onOutput = () => {}, { cli, resources, env = process.env } = {}) {
    super(root, settings, onOutput, { emulatorEnabled: false });
    Object.assign(this, { hle: cli, resources, env });
    this.hlePackage = null;
  }
  // The launcher's APK reader (aapt2 from the Android SDK) gives the icon and
  // the ovrport marker; without an SDK the container tool's own reader gives
  // the identity, which is all Play needs.
  async inspect(apk, { allowSplit = false } = {}) {
    try {
      const data = JSON.parse(await run(pythonCommand(), [path.join(this.root, 'launcher/inspect_apk.py'), '--apk', apk, '--sdk', this.resources.sdk, ...(allowSplit ? ['--allow-split'] : [])]));
      validPackage(data.package);
      return { ...data, apk: path.resolve(apk), source: 'local', id: `local:${data.package}` };
    } catch (error) {
      let info;
      try { info = await this.hle.info(checkedPath(path.resolve(apk), 'APK path')); } catch { throw error; }
      validPackage(info.package);
      if (!info.activity) throw new Error('APK does not contain a launchable Android application');
      return { package: info.package, activity: `${info.package}/${info.activity}`, split: '', versionCode: String(info.versionCode ?? ''),
        name: info.label || info.package, version: info.version || '', image: '', patched: false, nativeAbis: [],
        apk: path.resolve(apk), source: 'local', id: `local:${info.package}` };
    }
  }
  async installed() {
    try { return new Set((await this.hle.list()).map(item => item.package).filter(Boolean)); } catch { return null; }
  }
  async importInstalled(packageName) {
    validPackage(packageName);
    const info = await this.hle.info(packageName);
    if (!info.activity) return null;
    return { id: `local:${packageName}`, package: packageName, activity: `${packageName}/${info.activity}`, name: info.label || packageName,
      version: info.version || '', source: 'installed', installed: true, image: '' };
  }
  async install(game, update = () => {}) {
    validPackage(game.package);
    if (this.child) throw new Error('Close the running game before installing.');
    if (!game.apk) throw new Error('Import or download an APK first.');
    if (!await isFile(game.apk)) throw new Error(`The APK is missing: ${game.apk}. Download or import the game again.`);
    if ((game.files || []).some(file => file.kind === 'split')) throw new Error('The HLE runtime does not run split APKs yet. Use a build of the game as one APK (Meta store downloads are).');
    update('Preparing content files');
    const { obb, external } = hleGameFiles(game);
    for (const file of [...obb, ...external]) if (!await isFile(file.host)) throw new Error(`Content file is missing: ${file.host}. Download the game again.`);
    // axrb-container copies the folder. APFS clones make the staged copy free.
    const staging = obb.length ? path.join(this.resources.containers, '.axrb-launcher-staging', game.package) : null;
    try {
      if (staging) {
        await fs.rm(staging, { recursive: true, force: true });
        await fs.mkdir(staging, { recursive: true });
        for (const file of obb) {
          const target = path.join(staging, ...file.name.split('/'));
          await fs.mkdir(path.dirname(target), { recursive: true });
          await fs.copyFile(file.host, target, constants.COPYFILE_FICLONE);
        }
      }
      update('Installing into its container');
      await this.hle.install({ apk: path.resolve(game.apk), obbDir: staging }, { onOutput: (text, metadata) => this.onOutput(text, { tag: 'install', ...metadata }) });
    } finally { if (staging) await fs.rm(staging, { recursive: true, force: true }).catch(() => {}); }
    if (external.length) {
      const info = await this.hle.info(game.package);
      await seedExternalStorage(path.join(info.directory, 'data'), external);
    }
  }
  async uninstall(game, update = () => {}) {
    validPackage(game.package);
    if (this.child) throw new Error('Close the running game before uninstalling.');
    update('Removing its container');
    await this.hle.uninstall(game.package, { onOutput: (text, metadata) => this.onOutput(text, { tag: 'uninstall', ...metadata }) });
  }
  // Runs `axrb-container run`. onExit(code, detail) follows Runtime.launch:
  // code 0 is a clean end, anything else carries the tail of the log.
  launch(game, onExit, _compatibility = {}, options = {}) {
    if (this.child) throw new Error('A game is already running.');
    validPackage(game.package);
    const sessionId = options?.sessionId;
    if (sessionId !== undefined && !/^[a-f0-9]{8}$/.test(sessionId)) throw new Error('Invalid session identifier.');
    const env = { ANDROID_HOME: this.env.ANDROID_HOME || this.resources.sdk, RINCAST_BRIDGE_SOCKET: this.resources.socket,
      ...(this.settings.gameplayWindow === false ? { AXRB_XR_GAMEPLAY_WINDOW: '0' } : {}),
      ...(this.settings.hleAngleDir ? { AXRB_ANGLE_DIR: this.settings.hleAngleDir } : {}) };
    const child = this.hle.start(game.package, { env });
    this.child = child; this.game = game.id; this.hlePackage = game.package; this.direct = false;
    this.fpsHudEvent = null; this.bridgeStopEvent = null;
    let tail = '', finished = false, drain = null;
    child.stdout.setEncoding('utf8'); child.stderr.setEncoding('utf8');
    const stdout = { stream: `${child.pid}:stdout`, tag: 'game launch' }, stderr = { stream: `${child.pid}:stderr`, tag: 'game launch' };
    child.stdout.on('data', text => { tail = (tail + text).slice(-4000); this.onOutput(text, stdout); });
    child.stderr.on('data', text => { tail = (tail + text).slice(-4000); this.onOutput(text, stderr); });
    child.stdout.on('error', () => {}); child.stderr.on('error', () => {});
    const end = (code, error) => {
      if (finished) return;
      finished = true; clearTimeout(drain);
      this.onOutput('', { ...stdout, end: true }); this.onOutput('', { ...stderr, end: true });
      if (this.child === child) { this.child = null; this.game = null; this.hlePackage = null; }
      onExit(code, error || tail);
    };
    child.on('error', error => end(1, `Could not start axrb-container: ${error.code || error.message}`));
    child.on('exit', (code, signal) => { drain = setTimeout(() => end(code ?? (signal ? 1 : null)), 500); });
    child.on('close', (code, signal) => end(code ?? (signal ? 1 : null)));
  }
  async status() { return { running: Boolean(this.child), pid: this.child?.pid ?? null, count: this.child ? 1 : 0, adbState: '' }; }
  // Asks the game to end as closing its window does; the runtime ends one that
  // does not finish within 20 s, and the session is killed after that.
  async stop() {
    const child = this.child, packageName = this.hlePackage;
    if (!child || !packageName) return;
    try { await this.hle.stop(packageName, { onOutput: (text, metadata) => this.onOutput(text, { tag: 'stop', ...metadata }) }); }
    catch (error) { this.onOutput(`axrb-container stop failed: ${error.message}\n`, { tag: 'stop', level: 'E' }); }
    const deadline = Date.now() + 5000;
    while (this.child === child && child.exitCode === null && child.signalCode === null && Date.now() < deadline) await new Promise(resolve => setTimeout(resolve, 100));
    if (this.child === child && child.exitCode === null && child.signalCode === null) child.kill('SIGTERM');
  }
  async setFpsHud(enabled) {
    if (typeof enabled !== 'boolean') throw new Error('Invalid FPS HUD setting.');
    this.settings.fpsHud = enabled;
  }
}

// First-run setup of the macOS build: nothing is downloaded or installed. It
// checks that the HLE build and what it loads at run time are there
// (docs/macos_build.md, "What it needs"), and says what is missing.
export class HleSetup {
  constructor({ directory, runtime, resources, changed = () => {}, portableRoot, onOutput = () => {},
    recommendedDirectory = directory, recommendedDownloadDirectory = runtime?.settings?.downloadDir,
    totalMemory = () => os.totalmem(), env = process.env }) {
    Object.assign(this, { directory, runtime, resources, changed, portableRoot, onOutput, totalMemory, env });
    this.status = { backend: 'hle', phase: 'checking', directory, recommendedDirectory, recommendedDownloadDirectory,
      downloadDirectory: runtime?.settings?.downloadDir || recommendedDownloadDirectory,
      hle: null, emulatorDisabled: true, active: false, logs: [] };
  }
  environment() { process.env.AXRB_DATA_HOME = path.join(this.directory, 'output'); }
  // What the runtime needs, each with where it was found. required: Play is
  // refused without it. The rest is reported but does not block.
  async inspectHle() {
    const { bin, sdk } = this.resources, env = this.env;
    const files = await findRuntimeFiles(bin);
    const [container, runtime, jdk, vulkan, angle, rincast] = await Promise.all([isFile(this.resources.container), isFile(this.resources.runtime),
      findJdk({ env }), findVulkan({ bin, sdk, env }), findAngle({ bin, sdk, env }), rincastListening(this.resources.socket)]);
    const item = (id, label, found, required, detail, help) => ({ id, label, ok: Boolean(found), required, detail: found ? detail || String(found) : '', help });
    return { bin, containers: this.resources.containers, checks: [
      item('container', 'axrb-container', container, true, this.resources.container, 'Build AXRB for macOS: cmake --preset macos && cmake --build --preset macos -j3 (in direct/).'),
      item('runtime', 'HLE runtime (axrb-hle)', runtime, true, this.resources.runtime, 'Build AXRB for macOS (see above).'),
      item('framework', 'AXRB Android framework', files.framework, true, files.framework, 'python3 direct/framework/build.py --out build/macos/framework'),
      item('guest', 'AXRB guest libraries', files.guest, true, files.guest, 'Build AXRB with the Android NDK 29 (see docs/macos_build.md).'),
      item('jdk', 'JDK 21', jdk, true, jdk, 'brew install openjdk@21'),
      item('vulkan', 'Vulkan (MoltenVK)', vulkan, true, vulkan, 'brew install molten-vk'),
      item('angle', 'OpenGL ES (ANGLE on Metal)', angle, false, angle, 'For OpenGL ES games: install the Android SDK emulator package, or set AXRB_ANGLE_DIR.'),
      item('rincast', 'RinCast streamer', rincast, false, `listening on ${this.resources.socket}`, 'For VR in a headset: start rincast-streamer from Terminal before Play.'),
    ] };
  }
  async inspect() { return { ready: (await this.check()).phase === 'ready' }; }
  async check() {
    const hle = await this.inspectHle();
    const memoryGB = this.totalMemory() / 1024 ** 3;
    const phase = memoryGB < buildProfile.minimumMemoryGB ? 'unsupported' : hle.checks.some(check => check.required && !check.ok) ? 'missing' : 'ready';
    this.status = { ...this.status, hle, memoryGB, phase, directory: this.directory };
    this.changed();
    return this.status;
  }
  // Nothing to install: "Continue" and "Check again" look again.
  start() { return this.check(); }
  skipEmulator() { return this.check(); }
  cancel() {}
}
