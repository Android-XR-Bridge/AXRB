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
import { HleCli, HleRuntime, HleSetup, builtJava, findAngle, findJdk, findOpenXr, hleResources } from '../core/hle.mjs';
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

test('Java: the variables, setup\u2019s own, then Program Files; only a 64-bit 21', async t => {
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
  const own = await fakeJdk(path.join(dir, 'hle-deps', 'jdk')), home = await fakeJdk(path.join(dir, 'home')), named = await fakeJdk(path.join(dir, 'named'));
  assert.equal(await findJdk({ host, env: { ProgramFiles: programs }, extras: [own] }), own);
  assert.equal(await findJdk({ host, env: { ProgramFiles: programs, JAVA_HOME: home }, extras: [own] }), home);
  assert.equal(await findJdk({ host, env: { ProgramFiles: programs, JAVA_HOME: home, AXRB_JDK: named }, extras: [own] }), named);
});

test('Java: a packaged runtime takes only the one it was built with', async t => {
  const dir = await temporary(t), programs = path.join(dir, 'Program Files'), built = { version: TEMURIN_21.version, vendor: TEMURIN_21.vendor };
  const own = path.join(dir, 'hle-deps', 'jdk'), env = { ProgramFiles: programs };
  // Another update, another build of the same update, and another vendor's.
  await fakeJdk(path.join(programs, 'Java', 'jdk-21.0.10'), { version: '21.0.10', build: '8', vendor: 'Oracle Corporation' });
  await fakeJdk(path.join(programs, 'Eclipse Adoptium', 'jdk-21.0.13.1'), { build: '1' });
  await fakeJdk(path.join(programs, 'Microsoft', 'jdk-21.0.13.1'), { vendor: 'Microsoft' });
  await fakeJdk(own, { version: '21.0.9' });  // from an older AXRB
  const home = await fakeJdk(path.join(dir, 'home'), { version: '21.0.12' });
  assert.equal(await findJdk({ host, env: { ...env, JAVA_HOME: home }, extras: [own], built }), '');
  // The same folders do in a source checkout, which records nothing.
  assert.equal(await findJdk({ host, env: { ...env, JAVA_HOME: home }, extras: [own] }), home);
  // A developer's word counts, as long as it is a Java 21.
  assert.equal(await findJdk({ host, env: { ...env, AXRB_JDK: home }, extras: [own], built }), home);
  const right = await fakeJdk(path.join(programs, 'Eclipse Adoptium', 'jdk-21.0.13.1+2'));
  assert.equal(await findJdk({ host, env: { ...env, JAVA_HOME: home }, extras: [own], built }), right);
  assert.equal(await findJdk({ host, env, extras: [await fakeJdk(own)], built }), own);
  assert.deepEqual(await javaRelease(own), { ...built, feature: '21', x64: true });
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
  await touch(path.join(dir, 'windows', 'System32', 'vulkan-1.dll'));
  const installed = [];
  setup.installers = {
    jdk: async ({ runtimeDirectory }) => { installed.push('jdk'); return fakeJdk(path.join(runtimeDirectory, 'hle-deps', 'jdk')); },
    angle: async ({ runtimeDirectory }) => { installed.push('angle'); return fakeAngle(path.join(runtimeDirectory, 'hle-deps', 'angle')); },
  };
  const environment = { ...process.env };
  t.after(() => { for (const name of ['AXRB_JDK', 'AXRB_LAUNCHER_JDK', 'AXRB_ANGLE_DIR', 'AXRB_DATA_HOME']) if (environment[name] === undefined) delete process.env[name]; else process.env[name] = environment[name]; });
  const check = id => setup.status.hle.checks.find(item => item.id === id);
  return { dir, setup, saved, installed, check };
}

test('setup asks for the folders once, brings what is missing, and is ready', async t => {
  const { dir, setup, saved, installed, check } = await windowsPc(t);
  assert.equal((await setup.check()).phase, 'install');
  assert.deepEqual([check('jdk').ok, check('jdk').required, check('angle').ok, check('angle').required], [false, true, false, false]);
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
  assert.deepEqual(installed, ['jdk', 'angle']);
  assert.equal(status.hle.containers, path.join(folders.runtimeDirectory, 'containers'));
  assert.equal(setup.runtime.settings.downloadDir, folders.downloadDirectory);
  assert.equal(setup.runtime.settings.sdk, path.join(folders.runtimeDirectory, 'sdk'));
  assert.equal(check('jdk').detail, path.join(folders.runtimeDirectory, 'hle-deps', 'jdk'));
  assert.equal(process.env.AXRB_JDK, check('jdk').detail);
  assert.equal((await readReceipt(folders.runtimeDirectory)).configured, true);
  // The installed games are in that folder now: a later setup leaves it alone.
  await setup.start({ runtimeDirectory: path.join(dir, 'elsewhere'), accepted: true });
  assert.equal(setup.directory, folders.runtimeDirectory);
});

test('setup without OpenGL ES is complete, and can add it later', async t => {
  const { setup, installed, check } = await windowsPc(t);
  assert.equal((await setup.start({ skipAngle: true })).phase, 'ready');
  assert.deepEqual(installed, ['jdk']);
  assert.equal(check('angle').ok, false);
  assert.equal((await setup.start({ accepted: true })).phase, 'ready');
  assert.deepEqual(installed, ['jdk', 'angle']);
  assert.equal(check('angle').ok, true);
});

test('with Java and ANGLE on the PC setup only asks for the folders', async t => {
  const { dir, setup, installed } = await windowsPc(t);
  await fakeJdk(path.join(dir, 'programs', 'Java', 'jdk-21')); await fakeAngle(path.join(dir, 'local', 'Android', 'Sdk', 'emulator', 'lib64', 'gles_angle'));
  assert.equal((await setup.check()).phase, 'install');
  assert.equal((await setup.start({})).phase, 'ready');
  assert.deepEqual(installed, []);
  // A new start with the same folder is ready at once; without its Java, setup is back.
  assert.equal((await setup.check()).phase, 'ready');
  await fs.rm(path.join(dir, 'programs'), { recursive: true });
  assert.equal((await setup.check()).phase, 'install');
  assert.equal(setup.status.configured, true);
});

test('after an update that needs another Java, setup is back and replaces its own', async t => {
  const { dir, setup, installed, check } = await windowsPc(t), record = path.join(dir, 'resources', 'hle', 'distribution.json');
  const builtWith = version => touch(record, JSON.stringify({ version: 1, java: { version, vendor: TEMURIN_21.vendor }, sha256: {} }));
  await builtWith(TEMURIN_21.version);
  assert.deepEqual(await builtJava(setup.resources.bin), { version: TEMURIN_21.version, vendor: TEMURIN_21.vendor });
  assert.equal((await setup.start({ skipAngle: true })).phase, 'ready');
  // The next version of AXRB, started by the update with this one's variables.
  assert.equal(setup.env.AXRB_JDK, check('jdk').detail);
  await builtWith('21.0.14+7');
  assert.equal((await setup.check()).phase, 'install');
  assert.deepEqual([check('jdk').ok, setup.status.configured], [false, true]);
  setup.installers.jdk = async ({ runtimeDirectory }) => { installed.push('new'); return fakeJdk(path.join(runtimeDirectory, 'hle-deps', 'jdk'), { version: '21.0.14', build: '7' }); };
  assert.equal((await setup.start({ skipAngle: true })).phase, 'ready');
  assert.deepEqual(installed, ['jdk', 'new']);
  // A package may also bring its Java along: then nothing is downloaded.
  const bundled = await windowsPc(t); await touch(path.join(bundled.dir, 'resources', 'hle', 'distribution.json'), JSON.stringify({ java: { version: TEMURIN_21.version, vendor: TEMURIN_21.vendor } }));
  const jre = await fakeJdk(path.join(bundled.dir, 'resources', 'hle', 'jdk'));
  assert.equal((await bundled.setup.start({ skipAngle: true })).phase, 'ready');
  assert.deepEqual([bundled.installed, bundled.check('jdk').detail], [[], jre]);
  // A developer's AXRB_JDK stays a developer's after the first check.
  const other = await windowsPc(t, { env: { AXRB_JDK: await fakeJdk(path.join(dir, 'other'), { version: '21.0.2' }) } });
  await touch(path.join(other.dir, 'resources', 'hle', 'distribution.json'), JSON.stringify({ java: { version: TEMURIN_21.version, vendor: TEMURIN_21.vendor } }));
  for (let i = 0; i < 2; i++) { await other.setup.check(); assert.equal(other.check('jdk').detail, path.join(dir, 'other')); }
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
  const working = setup.installers.jdk;
  setup.installers.jdk = async () => { throw new Error('Download failed (503)'); };
  await assert.rejects(setup.start({ skipAngle: true, runtimeDirectory: path.join(dir, 'first') }), /503/);
  assert.deepEqual([setup.status.phase, setup.status.active, setup.status.error, setup.status.configured], ['install', false, 'Download failed (503)', false]);
  setup.installers.jdk = ({ signal }) => new Promise((_, reject) => signal.addEventListener('abort', () => reject(signal.reason)));
  const started = setup.start({ skipAngle: true });
  while (setup.status.phase !== 'installing') await new Promise(resolve => setTimeout(resolve, 5));
  await assert.rejects(setup.start({ skipAngle: true }), /already running/);
  setup.cancel();
  await assert.rejects(started, /Cancelled/);
  setup.installers.jdk = working;
  assert.equal((await setup.start({ skipAngle: true, runtimeDirectory: path.join(dir, 'second') })).phase, 'ready');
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
