// What the HLE backend (core/hle.mjs, core/hle-deps.mjs) does only on Windows:
// file names, search orders, first-run setup, the OpenXR runtime, and which
// requests a release build takes. Files are stand-ins and nothing is downloaded,
// so all but the process test run on every system.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs/promises';
import os from 'node:os';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { HleCli, HleRuntime, HleSetup, findAngle, findJdk, findOpenXr, hleResources } from '../core/hle.mjs';
import { EMULATOR_ANGLE, TEMURIN_21, javaRelease, jdkHome, readReceipt, sameJava } from '../core/hle-deps.mjs';
import { buildProfile, checkBackendRequest, windowsUsesHle } from '../core/build-profile.mjs';

const host = 'windows';
const fixture = path.join(path.dirname(fileURLToPath(import.meta.url)), 'fixtures', 'fake-axrb-container.mjs');
async function temporary(t) {
  const dir = await fs.mkdtemp(path.join(os.tmpdir(), 'axrb-hle-windows-'));
  t.after(() => fs.rm(dir, { recursive: true, force: true, maxRetries: 5 }));
  return dir;
}
async function touch(file, text = '') { await fs.mkdir(path.dirname(file), { recursive: true }); await fs.writeFile(file, text); return file; }
async function fakeJdk(home, { version = '21.0.13.1', build = '2', vendor = 'Eclipse Adoptium', arch = 'x86_64' } = {}) {
  await touch(path.join(home, 'bin', 'server', 'jvm.dll')); await touch(path.join(home, 'bin', 'java.exe'));
  await touch(path.join(home, 'release'), `IMPLEMENTOR="${vendor}"\nJAVA_RUNTIME_VERSION="${version}+${build}-LTS"\nJAVA_VERSION="${version}"\nOS_ARCH="${arch}"\n`);
  return home;
}
async function fakeAngle(directory) { for (const name of ['libEGL.dll', 'libGLESv2.dll', 'vulkan-1.dll']) await touch(path.join(directory, name)); return directory; }

test('a build without the older backends plays through the HLE runtime and refuses them', () => {
  const profile = { ...buildProfile, emulatorEnabled: false, artDirectEnabled: false };
  assert.equal(windowsUsesHle(profile), true);
  // Either flag brings the older launcher back.
  assert.equal(windowsUsesHle({ ...profile, artDirectEnabled: true }), false);
  assert.equal(windowsUsesHle({ ...profile, emulatorEnabled: true }), false);
  const release = { hle: true, windows: true };
  assert.doesNotThrow(() => checkBackendRequest('play', ['id'], false, release));
  assert.doesNotThrow(() => checkBackendRequest('play', ['id', 'hle'], false, release));
  assert.throws(() => checkBackendRequest('play', ['id', 'direct'], false, release), /older direct mode is not part of this build/);
  for (const backend of ['android', 'quest-bridge']) assert.throws(() => checkBackendRequest('play', ['id', backend], false, release), /disabled in this build/);
  // Installing is what the HLE runtime does, and the Quest import stays.
  for (const name of ['install', 'uninstall', 'removeImported', 'questDevices', 'questGames', 'questImport']) assert.doesNotThrow(() => checkBackendRequest(name, ['id'], false, release), name);
  for (const name of ['startAndroid', 'stopAndroid', 'permissions', 'setPermission', 'storage', 'setupResume', 'chooseSetupArchives', 'debloat']) assert.throws(() => checkBackendRequest(name, [], false, release), /Emulator backend is disabled/, name);
});

test('resources: the packaged runtime, a build, and containers in the chosen folder', () => {
  let chosen = path.join('/games', 'runtime');
  const packaged = hleResources({ host, packaged: true, resourcesPath: '/app/resources', env: {}, runtimeDirectory: () => chosen });
  assert.equal(packaged.container, path.normalize('/app/resources/hle/bin/axrb-container.exe'));
  assert.equal(packaged.runtime, path.normalize('/app/resources/hle/bin/axrb-direct.exe'));
  assert.equal(packaged.containers, path.normalize('/games/runtime/containers'));
  // Setup may still change the folder.
  chosen = path.join('/other');
  assert.equal(packaged.containers, path.normalize('/other/containers'));
  const cli = new HleCli({ container: 'x', containers: () => packaged.containers });
  assert.deepEqual(cli.args(['list']), ['--root', path.normalize('/other/containers'), 'list']);
  assert.equal(hleResources({ host, root: '/src', env: {} }).runtime, path.normalize('/src/build/direct/Release/axrb-direct.exe'));
  const named = hleResources({ host, root: '/src', env: { AXRB_HLE_BIN: '/b', AXRB_CONTAINERS: '/c' } });
  assert.deepEqual([named.bin, named.containers], ['/b', '/c']);
});

test('Java in a source checkout: the variables, then Program Files; only a 64-bit 21', async t => {
  const dir = await temporary(t), programs = path.join(dir, 'Program Files');
  const old = await fakeJdk(path.join(dir, 'jdk-17'), { version: '17.0.12' });
  const small = await fakeJdk(path.join(dir, 'jdk-21-x86'), { arch: 'x86' });
  assert.equal(await jdkHome(old, host), '');
  assert.equal(await jdkHome(small, host), '');
  assert.equal(await findJdk({ host, env: { JAVA_HOME: old, ProgramFiles: programs } }), '');
  await fakeJdk(path.join(programs, 'Microsoft', 'jdk-21.0.9'));
  assert.equal(await findJdk({ host, env: { JAVA_HOME: old, ProgramFiles: programs } }), path.join(programs, 'Microsoft', 'jdk-21.0.9'));
  await fakeJdk(path.join(programs, 'Eclipse Adoptium', 'jdk-21.0.5')); await fakeJdk(path.join(programs, 'Eclipse Adoptium', 'jdk-21.0.8'));
  assert.equal(await findJdk({ host, env: { ProgramFiles: programs } }), path.join(programs, 'Eclipse Adoptium', 'jdk-21.0.8'));
  const home = await fakeJdk(path.join(dir, 'home')), named = await fakeJdk(path.join(dir, 'named'));
  assert.equal(await findJdk({ host, env: { ProgramFiles: programs, JAVA_HOME: home } }), home);
  assert.equal(await findJdk({ host, env: { ProgramFiles: programs, JAVA_HOME: home, AXRB_JDK: named } }), named);
});

test('Java: a package uses its own, unless a developer names one', async t => {
  const dir = await temporary(t), programs = path.join(dir, 'Program Files'), bundled = path.join(dir, 'resources', 'hle', 'jdk');
  const home = await fakeJdk(path.join(dir, 'home')), env = { ProgramFiles: programs, JAVA_HOME: home };
  await fakeJdk(path.join(programs, 'Eclipse Adoptium', 'jdk-21.0.13.1+2'));
  // A package without it is broken: another Java of the PC does not fit its java-base-patch.jar.
  assert.equal(await findJdk({ host, env, bundled }), '');
  await fakeJdk(bundled);
  assert.equal(await findJdk({ host, env, bundled }), bundled);
  assert.equal(await findJdk({ host, env: { ...env, AXRB_JDK: home }, bundled }), home);
  // What the launcher of the version before an update found is not a developer's word.
  assert.equal(await findJdk({ host, env: { ...env, AXRB_JDK: home, AXRB_LAUNCHER_JDK: home }, bundled }), bundled);
  const own = await javaRelease(bundled);
  assert.deepEqual(own, { version: TEMURIN_21.version, vendor: TEMURIN_21.vendor, feature: '21', x64: true });
  assert.deepEqual([sameJava(own, TEMURIN_21), sameJava({ ...own, version: '21.0.13.1+1' }, TEMURIN_21), sameJava({ ...own, vendor: 'Microsoft' }, TEMURIN_21)], [true, false, false]);
  // Nothing equals a Java that says nothing about itself.
  assert.equal(sameJava({ version: '', vendor: '' }, { version: '', vendor: '' }), false);
});

test('ANGLE: the variable, beside the runtime, setup\u2019s own, then Android SDKs', async t => {
  const dir = await temporary(t), bin = path.join(dir, 'bin'), below = ['emulator', 'lib64', 'gles_angle'];
  const env = { LOCALAPPDATA: path.join(dir, 'local') };
  assert.equal(await findAngle({ host, bin, env }), '');
  // Without the Vulkan loader beside it ANGLE falls back to Direct3D 11.
  for (const name of ['libEGL.dll', 'libGLESv2.dll']) await touch(path.join(dir, 'half', name));
  assert.equal(await findAngle({ host, bin, env: { ...env, AXRB_ANGLE_DIR: path.join(dir, 'half') } }), '');
  const local = await fakeAngle(path.join(dir, 'local', 'Android', 'Sdk', ...below));
  assert.equal(await findAngle({ host, bin, env }), local);
  const sdk = await fakeAngle(path.join(dir, 'sdk', ...below));
  assert.equal(await findAngle({ host, bin, env: { ...env, ANDROID_HOME: path.join(dir, 'sdk') } }), sdk);
  assert.equal(await findAngle({ host, bin, env: { ...env, ANDROID_HOME: path.join(dir, 'sdk'), AXRB_HLE_ISOLATE_DEPS: '1' } }), '');
  const own = await fakeAngle(path.join(dir, 'hle-deps', 'angle'));
  assert.equal(await findAngle({ host, bin, env, extras: [own] }), own);
  const beside = await fakeAngle(path.join(bin, 'angle'));
  assert.equal(await findAngle({ host, bin, env, extras: [own] }), beside);
  assert.equal(await findAngle({ host, bin, env: { ...env, AXRB_ANGLE_DIR: sdk }, extras: [own] }), sdk);
});

test('OpenXR: the variable or the registry, and only a file that is there', async t => {
  const dir = await temporary(t);
  const steam = await touch(path.join(dir, 'steamxr_win64.json'), '\uFEFF{"file_format_version":"1.0.0","runtime":{"name":"SteamVR","library_path":"x.dll"}}');
  const plain = await touch(path.join(dir, 'other.json'), 'not json');
  assert.deepEqual(await findOpenXr({ env: {}, activeRuntime: async () => steam }), { found: true, detail: `SteamVR (${steam})` });
  assert.deepEqual(await findOpenXr({ env: { XR_RUNTIME_JSON: plain }, activeRuntime: async () => steam }), { found: true, detail: plain });
  assert.deepEqual(await findOpenXr({ env: {}, activeRuntime: async () => '' }), { found: false, detail: '' });
  const gone = path.join(dir, 'uninstalled.json');
  assert.deepEqual(await findOpenXr({ env: {}, activeRuntime: async () => gone }), { found: false, detail: gone });
  // Not being able to ask must not keep anyone from playing.
  assert.equal((await findOpenXr({ env: {}, activeRuntime: async () => { throw new Error('no python'); } })).found, true);
});

// A packaged runtime with all its files; nothing else on the PC.
async function windowsPc(t, { env = {}, openXr = { found: true, detail: 'SteamVR' }, memoryGB = 16, portableRoot = '' } = {}) {
  const dir = await temporary(t), saved = [];
  const setup = new HleSetup({ host, directory: path.join(dir, 'runtime'), portableRoot, changed: () => {}, totalMemory: () => memoryGB * 1024 ** 3,
    env: { LOCALAPPDATA: path.join(dir, 'local'), ProgramFiles: path.join(dir, 'programs'), SystemRoot: path.join(dir, 'windows'), ...env },
    runtime: { settings: { downloadDir: path.join(dir, 'downloads') } }, openXr: async () => openXr,
    select: async value => { saved.push(['select', value]); }, save: async value => { saved.push(['save', value]); },
    resources: hleResources({ host, packaged: true, resourcesPath: path.join(dir, 'resources'), env: {}, runtimeDirectory: () => setup.directory }) });
  for (const file of ['bin/axrb-container.exe', 'bin/axrb-direct.exe', 'bin/openxr_loader.dll', 'framework/framework.jar', 'guest/lib64/libaxrb_libc.so']) await touch(path.join(dir, 'resources', 'hle', file));
  const jdk = await fakeJdk(path.join(dir, 'resources', 'hle', 'jdk'));
  await touch(path.join(dir, 'windows', 'System32', 'vulkan-1.dll'));
  const installed = [];
  setup.installers = {
    angle: async ({ runtimeDirectory }) => { installed.push('angle'); return fakeAngle(path.join(runtimeDirectory, 'hle-deps', 'angle')); },
  };
  const environment = { ...process.env };
  t.after(() => { for (const name of ['AXRB_JDK', 'AXRB_LAUNCHER_JDK', 'AXRB_ANGLE_DIR', 'AXRB_DATA_HOME']) if (environment[name] === undefined) delete process.env[name]; else process.env[name] = environment[name]; });
  const check = id => setup.status.hle.checks.find(item => item.id === id);
  return { dir, setup, saved, installed, check, jdk };
}

test('setup asks for the folders once, brings what is missing, and is ready', async t => {
  const { dir, setup, saved, installed, check, jdk } = await windowsPc(t);
  assert.equal((await setup.check()).phase, 'install');
  assert.deepEqual([check('jdk').ok, check('jdk').required, check('angle').ok, check('angle').required], [true, true, false, false]);
  assert.equal(check('vulkan').ok, true);
  assert.match(check('openxr').detail, /SteamVR/);
  // OpenGL ES is a choice; the folders have to be usable.
  const folders = { runtimeDirectory: path.join(dir, 'chosen'), downloadDirectory: path.join(dir, 'my games') };
  await assert.rejects(setup.start(folders), /Accept the Android SDK license/);
  await assert.rejects(setup.start({ ...folders, runtimeDirectory: 'relative', accepted: true }), /absolute runtime data folder/);
  assert.deepEqual([saved, installed], [[], []]);
  const status = await setup.start({ ...folders, accepted: true });
  assert.equal(status.phase, 'ready');
  assert.deepEqual(saved, [['select', folders.runtimeDirectory], ['save', folders.runtimeDirectory]]);
  assert.deepEqual(installed, ['angle']);
  assert.equal(status.hle.containers, path.join(folders.runtimeDirectory, 'containers'));
  assert.equal(setup.runtime.settings.downloadDir, folders.downloadDirectory);
  assert.equal(setup.runtime.settings.sdk, path.join(folders.runtimeDirectory, 'sdk'));
  assert.deepEqual([check('jdk').detail, process.env.AXRB_JDK], [jdk, jdk]);
  assert.equal((await readReceipt(folders.runtimeDirectory)).configured, true);
  // The installed games are in that folder now: a later setup leaves it alone.
  await setup.start({ runtimeDirectory: path.join(dir, 'elsewhere'), accepted: true });
  assert.equal(setup.directory, folders.runtimeDirectory);
});

test('setup without OpenGL ES is complete, and can add it later', async t => {
  const { setup, installed, check } = await windowsPc(t);
  assert.equal((await setup.start({ skipAngle: true })).phase, 'ready');
  assert.deepEqual(installed, []);
  assert.equal(check('angle').ok, false);
  assert.equal((await setup.start({ accepted: true })).phase, 'ready');
  assert.deepEqual(installed, ['angle']);
  assert.equal(check('angle').ok, true);
});

test('with ANGLE on the PC setup only asks for the folders', async t => {
  const { dir, setup, installed } = await windowsPc(t);
  await fakeAngle(path.join(dir, 'local', 'Android', 'Sdk', 'emulator', 'lib64', 'gles_angle'));
  assert.equal((await setup.check()).phase, 'install');
  assert.equal((await setup.start({})).phase, 'ready');
  assert.deepEqual(installed, []);
  // A new start with the same folder is ready at once.
  assert.equal((await setup.check()).phase, 'ready');
});

test('a package without its Java is an incomplete installation', async t => {
  const { dir, setup, check } = await windowsPc(t);
  assert.equal((await setup.start({ skipAngle: true })).phase, 'ready');
  // The first check has set AXRB_JDK to it, and the next one is not misled by that.
  await fs.rm(path.join(dir, 'resources', 'hle', 'jdk'), { recursive: true });
  await fakeJdk(path.join(dir, 'programs', 'Java', 'jdk-21'));
  assert.equal((await setup.check()).phase, 'missing');
  assert.match(check('jdk').help, /Install AXRB-Emulatorless again/);
  await assert.rejects(setup.start({ skipAngle: true }), /incomplete/);
  // A developer's AXRB_JDK stays a developer's after the first check.
  const named = await fakeJdk(path.join(dir, 'other'), { version: '21.0.2' }), other = await windowsPc(t, { env: { AXRB_JDK: named } });
  for (let i = 0; i < 2; i++) { await other.setup.check(); assert.equal(other.check('jdk').detail, named); }
});

test('no OpenXR runtime and no Vulkan are said, and do not block', async t => {
  const { dir, setup, check } = await windowsPc(t, { openXr: { found: false, detail: '' } });
  await fs.rm(path.join(dir, 'windows'), { recursive: true });
  assert.equal((await setup.start({ skipAngle: true })).phase, 'ready');
  assert.deepEqual([check('openxr').ok, check('openxr').note], [false, 'for VR games']);
  assert.match(check('openxr').help, /No OpenXR runtime is active/);
  assert.match(check('vulkan').help, /graphics card/);
});

test('a broken installation, too little memory, and portable mode\u2019s folder rule', async t => {
  const broken = await windowsPc(t);
  await fs.rm(path.join(broken.dir, 'resources', 'hle', 'bin', 'openxr_loader.dll'));
  assert.equal((await broken.setup.check()).phase, 'missing');
  assert.match(broken.check('openxr-loader').help, /Install AXRB-Emulatorless again/);
  await assert.rejects(broken.setup.start({ accepted: true }), /incomplete/);
  assert.equal((await (await windowsPc(t, { memoryGB: 4 })).setup.start({ accepted: true })).phase, 'unsupported');
  const root = await temporary(t), portable = await windowsPc(t, { portableRoot: root });
  await assert.rejects(portable.setup.start({ skipAngle: true, runtimeDirectory: path.join(portable.dir, 'outside'), downloadDirectory: path.join(root, 'downloads') }), /Portable mode/);
});

test('a failed or cancelled download leaves setup open and the folder free to change', async t => {
  const { dir, setup } = await windowsPc(t);
  const working = setup.installers.angle;
  setup.installers.angle = async () => { throw new Error('Download failed (503)'); };
  await assert.rejects(setup.start({ accepted: true, runtimeDirectory: path.join(dir, 'first') }), /503/);
  assert.deepEqual([setup.status.phase, setup.status.active, setup.status.error, setup.status.configured], ['install', false, 'Download failed (503)', false]);
  setup.installers.angle = ({ signal }) => new Promise((_, reject) => signal.addEventListener('abort', () => reject(signal.reason)));
  const started = setup.start({ accepted: true });
  while (setup.status.phase !== 'installing') await new Promise(resolve => setTimeout(resolve, 5));
  await assert.rejects(setup.start({ skipAngle: true }), /already running/);
  setup.cancel();
  await assert.rejects(started, /Cancelled/);
  setup.installers.angle = working;
  assert.equal((await setup.start({ accepted: true, runtimeDirectory: path.join(dir, 'second') })).phase, 'ready');
  assert.equal(setup.directory, path.join(dir, 'second'));
});

test('the downloads are pinned Windows x64 archives', () => {
  for (const pins of [TEMURIN_21, EMULATOR_ANGLE]) {
    assert.match(pins.windows.x64.url, /^https:\/\/.*windows.*\.zip$/);
    assert.match(pins.windows.x64.sha256, /^[a-f0-9]{64}$/);
    assert.ok(pins.windows.x64.size > 1e8);
  }
  assert.ok(TEMURIN_21.windows.x64.url.includes(encodeURIComponent(TEMURIN_21.version)));
});

test('settings of a game are kept by axrb-container, and only those it knows are offered', async t => {
  const dir = await temporary(t), containers = path.join(dir, 'containers'), log = path.join(dir, 'calls.log');
  const env = { ...process.env, FAKE_LOG: log };
  const runtime = new HleRuntime(dir, {}, () => {}, { cli: new HleCli({ container: process.execPath, prefix: [fixture], containers, env }), resources: {}, env });
  const install = async (name, settings) => {
    const game = { package: name, apk: await touch(path.join(dir, name, 'base.apk'), JSON.stringify({ package: name, activity: `${name}.Main`, ...settings })) };
    await runtime.install(game);
    return game;
  };
  // A runtime without these settings, with one of them, and with both.
  assert.deepEqual(await runtime.gameSettings(await install('com.example.none', {})), {});
  assert.deepEqual(await runtime.gameSettings(await install('com.example.one', { textures: 'small' })), { textures: 'small' });
  const game = await install('com.example.both', { textures: 'exact', codeCache: 'off' });
  assert.deepEqual(await runtime.changeGameSetting(game, 'textures', 'small'), { textures: 'small', codeCache: 'off' });
  assert.deepEqual(await runtime.changeGameSetting(game, 'codeCache', 'on'), { textures: 'small', codeCache: 'on' });
  assert.deepEqual(await runtime.changeGameSetting(game, 'textures', 'exact'), { textures: 'exact', codeCache: 'on' });
  const sets = (await fs.readFile(log, 'utf8')).trim().split('\n').map(line => JSON.parse(line).args.slice(2)).filter(args => args[0] === 'set');
  // The default goes back as "", and so stays the runtime's.
  assert.deepEqual(sets, [['--textures', 'small'], ['--code-cache', 'on'], ['--textures', '']].map(args => ['set', game.package, ...args]));
  await assert.rejects(async () => runtime.changeGameSetting(game, 'textures', 'best'), /Unknown game setting/);
  await assert.rejects(async () => runtime.changeGameSetting(game, 'density', '300'), /Unknown game setting/);
  runtime.child = {};
  await assert.rejects(runtime.changeGameSetting(game, 'textures', 'off'), /Close the running game/);
});

test('stopping a game that does not answer ends its process too', { skip: process.platform !== 'win32' }, async t => {
  const dir = await temporary(t), containers = path.join(dir, 'containers'), pidFile = path.join(dir, 'game.pid');
  const env = { ...process.env, FAKE_LOG: path.join(dir, 'calls.log'), FAKE_STUCK: pidFile };
  const runtime = new HleRuntime(dir, {}, () => {}, { cli: new HleCli({ container: process.execPath, prefix: [fixture], containers, env }), resources: {}, env });
  const apk = await touch(path.join(dir, 'base.apk'), JSON.stringify({ package: 'com.example.vr', activity: 'com.example.vr.Main' }));
  await runtime.install({ package: 'com.example.vr', apk });
  const ended = new Promise(resolve => runtime.launch({ id: 'g', package: 'com.example.vr' }, resolve));
  let pid = 0;
  while (!pid) { pid = Number(await fs.readFile(pidFile, 'utf8').catch(() => '')); await new Promise(resolve => setTimeout(resolve, 20)); }
  const alive = () => { try { process.kill(pid, 0); return true; } catch { return false; } };
  assert.equal(alive(), true);
  await runtime.stop();
  await ended;
  for (let i = 0; i < 50 && alive(); i++) await new Promise(resolve => setTimeout(resolve, 20));
  assert.equal(alive(), false);
});
