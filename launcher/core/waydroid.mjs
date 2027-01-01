// Linux game runtime: Waydroid, driven through scripts/linux/axrb-waydroid
// (docs/linux_waydroid.md). Every CLI command prints one JSON object on its
// last stdout line with "ok": true|false and, on failure, "error"; this module
// turns those into resolved values and thrown errors.
import { spawn } from 'node:child_process';
import fs from 'node:fs/promises';
import path from 'node:path';
import { Runtime, validPackage } from './runtime.mjs';
import { assetDestination } from './game-files.mjs';
import { safeName } from './download.mjs';
import { writeAssetList } from './direct.mjs';
import { exists } from './setup.mjs';
import { pythonCommand } from './platform.mjs';

export const MINIMUM_WAYDROID = '1.6.3';
export const PLACEHOLDER_MARKER = 'AXRB-PLACEHOLDER';
// Image download and initialization go through Waydroid's OTA channel, which
// is several hundred megabytes; installs copy OBBs that can be gigabytes.
const SETUP_TIMEOUT = 90 * 60 * 1000;
const INSTALL_TIMEOUT = 30 * 60 * 1000;
const QUICK_TIMEOUT = 60 * 1000;

// Bundled Linux files. A packaged build keeps them in resources/linux (see
// docs/linux_waydroid.md, "Launcher"); a source checkout finds the helper
// beside this launcher and the built artifacts in out/linux. AXRB_* variables
// point at other copies, for testing a build against new artifacts.
export function linuxResources({ packaged = false, resourcesPath = '', root = '', env = process.env } = {}) {
  const base = packaged ? path.join(resourcesPath, 'linux') : null;
  return {
    cli: env.AXRB_WAYDROID_CLI || (base ? path.join(base, 'axrb-waydroid') : path.join(root, 'scripts/linux/axrb-waydroid')),
    host: env.AXRB_LINUX_HOST || path.join(base || path.join(root, 'out/linux'), 'axrb-host'),
    bridge: env.AXRB_DIGITALIS_BRIDGE || path.join(base || path.join(root, 'out/linux'), 'digitalis-bridge.tar.gz'),
    runtimeApk: env.AXRB_LINUX_RUNTIME_APK || path.join(base || path.join(root, 'out/linux'), 'axrb-openxr-runtime.apk'),
  };
}

const resourceLabels = { cli: 'Waydroid helper (axrb-waydroid)', host: 'Linux host bridge (axrb-host)',
  bridge: 'Digitalis bridge archive', runtimeApk: 'AXRB OpenXR runtime APK' };
// A build made without one of the artifacts carries a placeholder that names
// itself, so the launcher can say what is missing instead of running it.
export async function checkResources(resources) {
  const result = {};
  for (const [name, file] of Object.entries(resources)) {
    let state = 'ok';
    try {
      const handle = await fs.open(file);
      try {
        const stat = await handle.stat();
        if (!stat.isFile()) state = 'missing';
        else if (!stat.size) state = 'empty';
        else {
          const { buffer, bytesRead } = await handle.read(Buffer.alloc(512), 0, 512, 0);
          if (buffer.subarray(0, bytesRead).toString('latin1').includes(PLACEHOLDER_MARKER)) state = 'placeholder';
        }
      } finally { await handle.close(); }
    } catch { state = 'missing'; }
    result[name] = { label: resourceLabels[name] || name, path: file, state };
  }
  return result;
}
export function resourceProblem(checked, names) {
  const bad = names.map(name => checked[name]).filter(item => item && item.state !== 'ok');
  if (!bad.length) return '';
  return `This AXRB build is missing ${bad.map(item => `${item.label} (${item.state === 'placeholder' ? 'placeholder' : item.state})`).join(', ')}. Install a build that includes the Linux runtime files.`;
}

// The last non-empty stdout line that parses as a JSON object. Progress text
// before it is the CLI's log and is not interpreted.
export function parseResult(stdout) {
  const lines = String(stdout ?? '').split(/\r?\n/).map(line => line.trim()).filter(Boolean);
  for (let index = lines.length - 1; index >= 0; index--) {
    if (!lines[index].startsWith('{')) continue;
    try {
      const value = JSON.parse(lines[index]);
      if (value && typeof value === 'object' && !Array.isArray(value)) return value;
    } catch { /* A log line that happens to start with a brace. */ }
    break;
  }
  return null;
}

export function compareVersions(a, b) {
  const parse = value => (/(\d+)(?:\.(\d+))?(?:\.(\d+))?/.exec(String(value ?? '')) || []).slice(1).map(n => Number(n || 0));
  const [x, y] = [parse(a), parse(b)];
  if (!x.length || !y.length) return NaN;
  for (let i = 0; i < 3; i++) if (x[i] !== y[i]) return x[i] < y[i] ? -1 : 1;
  return 0;
}

// The helper's status (scripts/linux/axrb-waydroid command_status):
//   waydroid: "1.6.3" | null, supported, initialized, gateway, gpus, warning,
//   system_ota, android16, bridge_properties, bridge: <state> | null,
//   session, container, ip
// The runtime app is not reported. Other spellings (*_installed, nested
// objects) are accepted too. A value the helper does not report is null
// (unknown), which the launcher must not read as "missing".
export function normalizeStatus(raw = {}) {
  const pick = (...keys) => {
    for (const key of keys) {
      const value = key.split('.').reduce((object, part) => object?.[part], raw);
      if (value !== undefined && value !== null && value !== '') return value;
    }
    return undefined;
  };
  const flag = value => value === undefined ? null : value && typeof value === 'object' ? Boolean(value.installed ?? value.initialized ?? true) : value === true || value === 'true' || value === 'yes' || value === 1;
  const text = value => value === undefined ? '' : typeof value === 'object' ? String(value.state ?? value.version ?? value.name ?? '') : String(value);
  const version = text(pick('waydroid_version', 'waydroidVersion', 'waydroid.version', 'waydroid', 'version'));
  // The bridge is installed when its file record exists and the native bridge
  // property points at it; either one reported absent means it is not.
  let bridge = flag(pick('bridge_installed', 'bridgeInstalled'));
  if (bridge === null) {
    if (raw.bridge_properties === false || ('bridge' in raw && raw.bridge === null)) bridge = false;
    else if (raw.bridge !== undefined || raw.bridge_properties === true) bridge = flag(raw.bridge ?? true);
  }
  const ota = text(pick('system_ota'));
  return {
    version,
    supported: version ? compareVersions(version, MINIMUM_WAYDROID) >= 0 : false,
    initialized: flag(pick('initialized', 'waydroid.initialized')),
    android16: typeof raw.android16 === 'boolean' ? raw.android16 : null,
    image: text(pick('image_version', 'imageVersion', 'image.version', 'image')) || (raw.android16 === true ? 'Android 16 (WayDroid-ATV a16-qpr2)' : ota),
    session: text(pick('session_state', 'sessionState', 'session.state', 'session')),
    bridge,
    runtime: flag(pick('runtime_installed', 'runtimeInstalled', 'runtime')),
    ip: text(pick('container_ip', 'containerIp', 'ip')),
    gateway: text(pick('gateway', 'container_gateway', 'containerGateway')),
    warning: typeof raw.warning === 'string' ? raw.warning : '',
  };
}

// The helper starts the activity as a component (am start -n package/class);
// the launcher holds a class read from the APK, or a component.
export function activityComponent(packageName, activity) {
  let owner = packageName, value = String(activity || '');
  if (value.includes('/')) [owner, value] = value.split('/');
  if (owner !== packageName) throw new Error('Invalid launch activity. Import the game again.');
  if (value.startsWith('.')) value = packageName + value;
  if (!/^[A-Za-z_][A-Za-z0-9_$]*(?:\.[A-Za-z_][A-Za-z0-9_$]*)+$/.test(value)) throw new Error('Invalid launch activity. Import the game again.');
  return `${packageName}/${value}`;
}

// Arguments must never be read as options of the helper.
function checkedArgument(value, label) {
  const text = String(value ?? '');
  if (!text || text.startsWith('-') || /[\0\r\n]/.test(text)) throw new Error(`Invalid ${label}.`);
  return text;
}

export class WaydroidCli {
  // interpreter/cli/waydroid are injectable so tests can run a fake helper.
  constructor({ cli, interpreter = pythonCommand(), waydroid = 'waydroid', adb = 'adb', env = process.env, onOutput = () => {} } = {}) {
    Object.assign(this, { cli, interpreter, waydroid, adb, env, onOutput });
  }
  // Starts the helper and returns { child, result }: result settles with the
  // parsed last-line JSON (ok: true) or rejects with its error.
  start(args, { timeout = QUICK_TIMEOUT, signal, onOutput = this.onOutput, tag = 'waydroid' } = {}) {
    if (signal?.aborted) return { child: null, result: Promise.reject(new Error('Cancelled')) };
    const child = spawn(this.interpreter, [this.cli, ...args], { stdio: ['ignore', 'pipe', 'pipe'], env: this.env, windowsHide: true });
    const result = new Promise((resolve, reject) => {
      let stdout = '', stderr = '', settled = false, drain = null, timedOut = false;
      child.stdout.setEncoding('utf8'); child.stderr.setEncoding('utf8');
      // The helper logs progress on stderr; failures arrive in the JSON result.
      const out = { stream: `${child.pid}:stdout`, tag }, err = { stream: `${child.pid}:stderr`, tag };
      child.stdout.on('data', text => { stdout = (stdout + text).slice(-1024 * 1024); onOutput(text, out); });
      child.stderr.on('data', text => { stderr = (stderr + text).slice(-16384); onOutput(text, err); });
      child.stdout.on('error', () => {}); child.stderr.on('error', () => {});
      const timer = timeout ? setTimeout(() => { timedOut = true; child.kill('SIGTERM'); }, timeout) : null;
      const abort = () => child.kill('SIGTERM');
      signal?.addEventListener('abort', abort, { once: true });
      const finish = (code, spawnError) => {
        if (settled) return;
        settled = true; clearTimeout(timer); clearTimeout(drain);
        signal?.removeEventListener('abort', abort);
        onOutput('', { ...out, end: true }); onOutput('', { ...err, end: true });
        if (spawnError) { reject(new Error(`Could not start the Waydroid helper: ${spawnError.code || spawnError.message}`)); return; }
        if (signal?.aborted) { reject(new Error('Cancelled')); return; }
        if (timedOut) { reject(new Error(`The Waydroid helper did not finish "${args[0]}" in time.`)); return; }
        const value = parseResult(stdout);
        if (!value) {
          const detail = (stderr || stdout).trim().slice(-2000);
          reject(new Error(`The Waydroid helper ended without a result (exit code ${code ?? 'unknown'}).${detail ? `\n${detail}` : ''}`));
          return;
        }
        if (value.ok !== true) {
          const error = new Error(typeof value.error === 'string' && value.error ? value.error : `axrb-waydroid ${args[0]} failed.`);
          error.result = value; error.exitCode = code;
          reject(error); return;
        }
        resolve({ ...value, exitCode: code });
      };
      child.on('error', error => finish(null, error));
      child.on('exit', code => { drain = setTimeout(() => finish(code), 500); });
      child.on('close', code => finish(code));
    });
    return { child, result };
  }
  call(args, options) { return this.start(args, options).result; }
  async status(options) { const raw = await this.call(['status'], options); return { ...normalizeStatus(raw), raw }; }
  // Independent of the helper: is Waydroid (or adb, which the helper uses to
  // reach Android) installed, and which version?
  probe({ timeout = 15000, command: program = this.waydroid, args = ['--version'] } = {}) {
    return new Promise(resolve => {
      let output = '', settled = false;
      const done = value => { if (!settled) { settled = true; clearTimeout(timer); resolve(value); } };
      let child;
      const [command, ...prefix] = Array.isArray(program) ? program : [program];
      try { child = spawn(command, [...prefix, ...args], { stdio: ['ignore', 'pipe', 'pipe'], env: this.env, windowsHide: true }); }
      catch (error) { resolve({ installed: false, version: '', error: error.message }); return; }
      const timer = setTimeout(() => { child.kill(); done({ installed: true, version: '', error: `${command} did not answer.` }); }, timeout);
      child.stdout.on('data', text => { output += text; });
      child.stderr.on('data', text => { output += text; });
      child.on('error', error => done({ installed: error.code !== 'ENOENT', version: '', error: error.code || error.message }));
      child.on('close', () => done({ installed: true, version: /(\d+\.\d+(?:\.\d+)?)/.exec(output)?.[1] || '' }));
    });
  }
  setup({ bridge, runtimeApk, image = 'a16' }, options = {}) {
    if (!['a16', 'keep'].includes(image)) throw new Error('Choose whether to replace the Waydroid image.');
    return this.call(['setup', '--bridge', checkedArgument(bridge, 'bridge archive'), '--runtime-apk', checkedArgument(runtimeApk, 'runtime APK'), '--image', image],
      { timeout: SETUP_TIMEOUT, tag: 'setup', ...options });
  }
  // assets: a file of "<Android/obb|data/... path>\t<host file>" lines, as
  // direct mode writes them (writeAssetList); obbDir: a flat folder of OBBs.
  install({ packageName, apk, splits = [], obbDir, assets }, options = {}) {
    const args = ['install', '--package', validPackage(packageName), '--apk', checkedArgument(apk, 'APK path')];
    for (const split of splits) args.push('--split', checkedArgument(split, 'split APK path'));
    if (obbDir) args.push('--obb-dir', checkedArgument(obbDir, 'OBB folder'));
    if (assets) args.push('--assets', checkedArgument(assets, 'asset list'));
    return this.call(args, { timeout: INSTALL_TIMEOUT, tag: 'install', ...options });
  }
  uninstall(packageName, options = {}) {
    return this.call(['uninstall', '--package', validPackage(packageName)], { timeout: 5 * 60 * 1000, tag: 'uninstall', ...options });
  }
  runArgs({ packageName, activity, host, title, logDir }) {
    const args = ['run', '--package', validPackage(packageName), '--activity', activityComponent(packageName, activity),
      '--host', checkedArgument(host, 'host bridge path'), '--title', checkedArgument(String(title || packageName).replace(/[\0\r\n]/g, ' ').trim() || packageName, 'game title')];
    if (logDir) args.push('--log-dir', checkedArgument(logDir, 'log folder'));
    return args;
  }
  stop(packageName, options = {}) {
    return this.call(['stop', '--package', validPackage(packageName)], { timeout: QUICK_TIMEOUT, tag: 'stop', ...options });
  }
}

// Every content file of a game with its Android path (Android/obb/<package>/...
// or Android/data/<package>/...), for the helper's --assets list. The files
// stay where the library keeps them; the helper pushes them over adb.
export function gameAssets(game) {
  return (game.files || []).filter(file => !['apk', 'split'].includes(file.kind)).map(file => {
    const guest = file.destination || `Android/obb/${game.package}/${safeName(path.basename(file.name || file.path))}`;
    assetDestination(game.package, guest);
    return { guest, host: file.path };
  });
}

// Runtime for the Linux build. Android lives in Waydroid, so everything the
// base class does through the emulator's ADB goes through the helper instead,
// and the emulator backend stays disabled exactly as in the Windows build.
export class WaydroidRuntime extends Runtime {
  constructor(root, settings, onOutput = () => {}, { cli, resources, stagingDirectory, logDirectory } = {}) {
    super(root, settings, onOutput, { emulatorEnabled: false });
    Object.assign(this, { waydroid: cli, resources, stagingDirectory, logDirectory });
    this.waydroidPackage = null;
  }
  // The helper has no package list, so the library's own record of what it
  // installed is the source; nothing is synchronized from Android.
  async installed() { return null; }
  async install(game, update = () => {}) {
    validPackage(game.package);
    if (this.child) throw new Error('Close the running game before installing.');
    if (!game.apk) throw new Error('Import or download an APK first.');
    if (!await exists(game.apk)) throw new Error(`The APK is missing: ${game.apk}. Download or import the game again.`);
    const splits = (game.files || []).filter(file => file.kind === 'split').map(file => file.path);
    for (const split of splits) if (!await exists(split)) throw new Error(`Split APK is missing: ${split}. Download the game again.`);
    update('Preparing content files');
    const files = gameAssets(game);
    const assets = files.length ? path.join(this.stagingDirectory || path.join(path.dirname(game.apk), '.axrb-waydroid'), `${game.package}.assets`) : null;
    if (assets) await writeAssetList(assets, files);
    try {
      update('Installing in Waydroid');
      await this.waydroid.install({ packageName: game.package, apk: game.apk, splits, assets }, { onOutput: (text, metadata) => this.onOutput(text, metadata) });
    } finally { if (assets) await fs.rm(assets, { force: true }).catch(() => {}); }
  }
  async uninstall(game, update = () => {}) {
    validPackage(game.package);
    if (game.package.startsWith('com.axrb.')) throw new Error('The AXRB runtime cannot be uninstalled here.');
    if (this.child) throw new Error('Close the running game before uninstalling.');
    update('Uninstalling from Waydroid');
    await this.waydroid.uninstall(game.package, { onOutput: (text, metadata) => this.onOutput(text, metadata) });
  }
  // Runs `axrb-waydroid run`, which returns when the game or the host bridge
  // ends. onExit(code, detail) follows Runtime.launch: code 0 is a clean end,
  // anything else carries the helper's error.
  launch(game, onExit, _compatibility = {}, options = {}) {
    if (this.child) throw new Error('A game is already running.');
    validPackage(game.package);
    const sessionId = options?.sessionId;
    if (sessionId !== undefined && !/^[a-f0-9]{8}$/.test(sessionId)) throw new Error('Invalid session identifier.');
    const args = this.waydroid.runArgs({ packageName: game.package, activity: game.activity, host: options.host || this.resources?.host,
      title: game.name || game.package, logDir: options.logDir || this.logDirectory });
    const { child, result } = this.waydroid.start(args, { timeout: 0, tag: 'game launch', onOutput: (text, metadata) => this.onOutput(text, metadata) });
    this.child = child; this.game = game.id; this.waydroidPackage = game.package; this.direct = false;
    this.fpsHudEvent = null; this.bridgeStopEvent = null;
    const end = (code, detail) => {
      if (this.child !== child) return;
      this.child = null; this.game = null; this.waydroidPackage = null;
      onExit(code, detail);
    };
    // run reports why the session ended: the game exited, it was stopped, or
    // the host bridge exited, a failure when it exited with an error.
    result.then(value => {
      if (value.reason === 'host bridge exited' && value.host_exit) {
        end(Number.isInteger(value.host_exit) && value.host_exit > 0 ? value.host_exit : 1,
          `The host bridge exited with code ${value.host_exit}. Check that the OpenXR runtime and headset are still running.${value.logs ? ` Logs: ${value.logs}` : ''}`);
      } else end(0, typeof value.reason === 'string' ? `Session ended: ${value.reason}.` : '');
    }, error => end(error.exitCode || 1, error.message));
  }
  async stop() {
    const child = this.child, packageName = this.waydroidPackage;
    if (!child || !packageName) return;
    try { await this.waydroid.stop(packageName, { onOutput: (text, metadata) => this.onOutput(text, metadata) }); }
    catch (error) { this.onOutput(`Waydroid stop failed: ${error.message}\n`, { tag: 'waydroid', level: 'E' }); }
    // `run` stops the host when the game ends; give it time, then end it.
    const deadline = Date.now() + 15000;
    while (this.child === child && child.exitCode === null && child.signalCode === null && Date.now() < deadline) await new Promise(resolve => setTimeout(resolve, 200));
    if (this.child === child && child.exitCode === null && child.signalCode === null) child.kill('SIGTERM');
  }
  async setFpsHud(enabled) {
    if (typeof enabled !== 'boolean') throw new Error('Invalid FPS HUD setting.');
    this.settings.fpsHud = enabled;
  }
}
