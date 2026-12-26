// The macOS and Windows backend (core/hle.mjs) against a stand-in for
// axrb-container (tests/fixtures/fake-axrb-container.mjs, run by this Node
// binary). The tests that start it run for the system they are on; what only
// looks at files names its host and runs everywhere. hle-windows.test.mjs has
// what only Windows does.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs/promises';
import os from 'node:os';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { HleCli, HleRuntime, HleSetup, findAngle, findJdk, hleGameFiles, hleResources } from '../core/hle.mjs';
import { hleHost } from '../core/hle-deps.mjs';
import { checkBackendRequest } from '../core/build-profile.mjs';
import { hostVariant } from '../core/platform.mjs';

const macos = hleHost() === 'macos';
const fixture = path.join(path.dirname(fileURLToPath(import.meta.url)), 'fixtures', 'fake-axrb-container.mjs');

async function setupFake(t, extraEnv = {}) {
  const dir = await fs.mkdtemp(path.join(os.tmpdir(), 'axrb-hle-'));
  t.after(() => fs.rm(dir, { recursive: true, force: true }));
  const bin = path.join(dir, 'bin'), containers = path.join(dir, 'containers'), log = path.join(dir, 'calls.log');
  await fs.mkdir(bin, { recursive: true });
  const container = path.join(bin, 'axrb-container');
  await fs.writeFile(container, '');
  const env = { ...process.env, FAKE_LOG: log, ...extraEnv };
  const cli = new HleCli({ container: process.execPath, prefix: [fixture], containers, env });
  const resources = { bin, container, runtime: path.join(bin, 'axrb-hle'), containers, sdk: path.join(dir, 'no-sdk'), socket: path.join(dir, 'rincast.sock') };
  const output = [];
  const runtime = new HleRuntime(path.join(dir, 'root'), { downloadDir: dir, sdk: resources.sdk }, text => output.push(text), { cli, resources, env });
  const calls = async () => (await fs.readFile(log, 'utf8').catch(() => '')).split('\n').filter(Boolean).map(line => JSON.parse(line));
  const apk = async (name, identity) => { const file = path.join(dir, name); await fs.writeFile(file, JSON.stringify(identity)); return file; };
  return { dir, bin, containers, cli, runtime, resources, calls, apk, output };
}
const game = { package: 'com.example.vr', label: 'Example VR', version: '1.2', activity: 'com.example.vr.Main' };

test('platform: macOS is the hle backend, Windows and Linux keep theirs', () => {
  assert.equal(hostVariant({ platform: 'darwin', arch: 'arm64', env: {} }), 'macos');
  assert.equal(hostVariant({ platform: 'darwin', arch: 'arm64', env: { AXRB_PLATFORM: 'frame' } }), 'frame');
  assert.equal(hostVariant({ platform: 'win32', arch: 'x64', env: {} }), 'windows');
  // Play takes only 'hle' on macOS; the emulator's and the Quest's requests are refused.
  assert.doesNotThrow(() => checkBackendRequest('play', ['id', 'hle'], false, { hle: true }));
  assert.doesNotThrow(() => checkBackendRequest('install', ['id'], false, { hle: true }));
  assert.throws(() => checkBackendRequest('play', ['id', 'direct'], false, { hle: true }), /macOS build/);
  assert.throws(() => checkBackendRequest('questDevices', [], false, { hle: true }), /macOS build/);
  assert.throws(() => checkBackendRequest('startAndroid', [], false, { hle: true }), /Emulator backend is disabled/);
  // A Windows build with the ART-based direct mode: that mode, no install.
  assert.doesNotThrow(() => checkBackendRequest('play', ['id', 'direct'], false, {}));
  assert.throws(() => checkBackendRequest('play', ['id', 'hle'], false, {}), /Emulator backend is disabled/);
});

test('resources follow the build, a packaged app and the variables', () => {
  const host = 'macos';
  const source = hleResources({ root: '/src/AXRB', env: {}, home: '/Users/a', host });
  assert.equal(source.container, path.normalize('/src/AXRB/build/macos/bin/axrb-container'));
  assert.equal(source.runtime, path.normalize('/src/AXRB/build/macos/bin/axrb-hle'));
  assert.equal(source.containers, path.normalize('/Users/a/Library/Application Support/AXRB/containers'));
  assert.equal(source.sdk, path.normalize('/Users/a/Library/Android/sdk'));
  assert.equal(source.socket, '/tmp/rincast-axrb-bridge.sock');
  const packaged = hleResources({ host, packaged: true, resourcesPath: '/App/Resources', env: { AXRB_CONTAINERS: '/c', ANDROID_HOME: '/sdk', RINCAST_BRIDGE_SOCKET: '/tmp/x.sock' } });
  assert.equal(packaged.container, path.normalize('/App/Resources/hle/bin/axrb-container'));
  assert.deepEqual([packaged.containers, packaged.sdk, packaged.socket], ['/c', '/sdk', '/tmp/x.sock']);
  assert.equal(hleResources({ host, root: '/r', env: { AXRB_HLE_BIN: '/b' } }).container, path.normalize('/b/axrb-container'));
});

test('expansion files go to --move-obb, app storage files are seeded, foreign paths are refused', () => {
  const files = [{ kind: 'apk', path: '/g/base.apk' }, { kind: 'obb', name: 'main.1.com.example.vr.obb', path: '/g/main.obb' },
    { kind: 'asset', destination: 'Android/obb/com.example.vr/sub/x.bundle', path: '/g/x.bundle' },
    { kind: 'asset', destination: 'Android/data/com.example.vr/files/save.dat', path: '/g/save.dat' }];
  assert.deepEqual(hleGameFiles({ package: 'com.example.vr', files }), {
    obb: [{ name: 'main.1.com.example.vr.obb', host: '/g/main.obb' }, { name: 'sub/x.bundle', host: '/g/x.bundle' }],
    external: [{ guest: 'Android/data/com.example.vr/files/save.dat', host: '/g/save.dat' }] });
  assert.throws(() => hleGameFiles({ package: 'com.example.vr', files: [{ kind: 'asset', destination: 'Android/obb/com.other/x', path: '/x' }] }));
});

test('install, list, import and uninstall go through axrb-container', async t => {
  const f = await setupFake(t);
  const base = await f.apk('base.apk', game);
  const obb = path.join(f.dir, 'main.obb'); await fs.writeFile(obb, 'expansion');
  const save = path.join(f.dir, 'save.dat'); await fs.writeFile(save, 'save');
  assert.deepEqual([...await f.runtime.installed()], []);
  const stages = [];
  await f.runtime.install({ package: game.package, apk: base, files: [{ kind: 'obb', name: 'main.1.com.example.vr.obb', path: obb },
    { kind: 'asset', destination: 'Android/data/com.example.vr/files/save.dat', path: save }] }, stage => stages.push(stage));
  assert.deepEqual(stages, ['Preparing content files', 'Installing into its container']);
  const install = (await f.calls()).find(call => call.args.includes('install'));
  assert.deepEqual(install.args.slice(0, 4), ['--root', f.containers, 'install', base]);
  assert.deepEqual(install.obb, [['main.1.com.example.vr.obb', 'expansion']]);
  // The staging folder is gone; the app's own file is in its storage.
  await assert.rejects(fs.access(path.join(f.containers, '.axrb-launcher-staging', game.package)));
  assert.equal(await fs.readFile(path.join(f.containers, game.package, 'data', 'sdcard', 'Android/data/com.example.vr/files/save.dat'), 'utf8'), 'save');
  assert.deepEqual([...await f.runtime.installed()], [game.package]);
  assert.deepEqual(await f.runtime.importInstalled(game.package), { id: `local:${game.package}`, package: game.package, activity: `${game.package}/${game.activity}`,
    name: 'Example VR', version: '1.2', source: 'installed', installed: true, image: '' });
  // Without an SDK the identity comes from the container tool's own reader.
  const identity = await f.runtime.inspect(base);
  assert.equal(identity.package, game.package);
  assert.equal(identity.activity, `${game.package}/${game.activity}`);
  assert.equal(identity.patched, false);
  await f.runtime.uninstall({ package: game.package });
  assert.deepEqual([...await f.runtime.installed()], []);
});

test('install refuses split APKs and missing files before calling the tool', async t => {
  const f = await setupFake(t);
  const base = await f.apk('base.apk', game);
  await assert.rejects(f.runtime.install({ package: game.package, apk: base, files: [{ kind: 'split', path: base }] }), /split APKs/);
  await assert.rejects(f.runtime.install({ package: game.package, apk: path.join(f.dir, 'gone.apk') }), /APK is missing/);
  await assert.rejects(f.runtime.install({ package: game.package, apk: base, files: [{ kind: 'obb', name: 'm.obb', path: path.join(f.dir, 'gone.obb') }] }), /Content file is missing/);
  assert.equal((await f.calls()).filter(call => call.args.includes('install')).length, 0);
});

test('launch runs the container until it ends; stop asks it to end', async t => {
  const f = await setupFake(t);
  await f.runtime.install({ package: game.package, apk: await f.apk('base.apk', game) });
  f.runtime.settings.hleAngleDir = '/opt/angle';
  const ended = new Promise(resolve => f.runtime.launch({ id: 'g1', package: game.package }, (code, detail) => resolve({ code, detail })));
  assert.equal(f.runtime.game, 'g1');
  assert.equal((await f.runtime.status()).running, true);
  assert.throws(() => f.runtime.launch({ id: 'g2', package: game.package }, () => {}), /already running/);
  await new Promise(resolve => setTimeout(resolve, 300));
  await f.runtime.stop();
  const { code, detail } = await ended;
  assert.equal(code, 0);
  assert.match(detail, /connected to RinCast/);
  assert.equal(f.runtime.child, null);
  assert.equal(f.runtime.game, null);
  const run = (await f.calls()).find(call => call.args.includes('run'));
  assert.deepEqual(run.args, ['--root', f.containers, 'run', game.package]);
  if (macos) assert.deepEqual(run.env, { RINCAST_BRIDGE_SOCKET: f.resources.socket, AXRB_ANGLE_DIR: '/opt/angle', ANDROID_HOME: process.env.ANDROID_HOME || f.resources.sdk });
  else assert.deepEqual([run.env.RINCAST_BRIDGE_SOCKET, run.env.AXRB_ANGLE_DIR], [undefined, '/opt/angle']);
  assert.ok((await f.calls()).some(call => call.args.includes('stop')));
  assert.match(f.output.join(''), /quest3 device/);
});

test('the gameplay window is on unless the setting turns it off', async t => {
  const f = await setupFake(t, { FAKE_RUN_MS: '50' });
  await f.runtime.install({ package: game.package, apk: await f.apk('base.apk', game) });
  for (const value of [undefined, true, false]) {
    f.runtime.settings.gameplayWindow = value;
    await new Promise(resolve => f.runtime.launch({ id: 'g1', package: game.package }, resolve));
  }
  const runs = (await f.calls()).filter(call => call.args.includes('run'));
  assert.deepEqual(runs.map(call => call.env.AXRB_XR_GAMEPLAY_WINDOW), [undefined, undefined, '0']);
});

test('a game that fails reports its exit code and log tail', async t => {
  const f = await setupFake(t, { FAKE_EXIT: '7', FAKE_RUN_MS: '50' });
  await f.runtime.install({ package: game.package, apk: await f.apk('base.apk', game) });
  const { code, detail } = await new Promise(resolve => f.runtime.launch({ id: 'g1', package: game.package }, (code, detail) => resolve({ code, detail })));
  assert.equal(code, 7);
  assert.match(detail, /quest3 device/);
  assert.throws(() => f.runtime.launch({ id: 'g1', package: '../evil' }, () => {}));
});

test('setup on macOS reports what the runtime needs and is ready only with all of it', { skip: !macos }, async t => {
  const f = await setupFake(t);
  const setup = new HleSetup({ directory: f.dir, runtime: f.runtime, resources: f.resources, env: {}, totalMemory: () => 8 * 1024 ** 3 });
  let status = await setup.check();
  assert.equal(status.backend, 'hle');
  assert.equal(status.phase, 'missing');
  const missing = status.hle.checks.filter(check => !check.ok).map(check => check.id);
  assert.ok(missing.includes('runtime') && missing.includes('framework') && missing.includes('guest'));
  assert.ok(!missing.includes('container'));
  // Optional parts never block.
  assert.equal(status.hle.checks.find(check => check.id === 'angle').required, false);
  assert.equal(status.hle.checks.find(check => check.id === 'rincast').required, false);
  assert.equal((await new HleSetup({ directory: f.dir, runtime: f.runtime, resources: f.resources, env: {}, totalMemory: () => 4 * 1024 ** 3 }).check()).phase, 'unsupported');
  // A complete build beside a JDK and MoltenVK named by the variables.
  await fs.writeFile(f.resources.runtime, '');
  for (const file of ['framework/framework.jar', 'guest/lib64/libaxrb_libc.so', 'jdk/lib/server/libjvm.dylib', 'jdk/bin/java', 'vk/libMoltenVK.dylib', 'angle/libEGL.dylib', 'angle/libGLESv2.dylib']) {
    await fs.mkdir(path.dirname(path.join(f.dir, file)), { recursive: true });
    await fs.writeFile(path.join(f.dir, file), '');
  }
  setup.env = { AXRB_JDK: path.join(f.dir, 'jdk'), AXRB_VULKAN_LIBRARY: path.join(f.dir, 'vk/libMoltenVK.dylib'), AXRB_ANGLE_DIR: path.join(f.dir, 'angle') };
  status = await setup.check();
  assert.equal(status.phase, 'ready', JSON.stringify(status.hle.checks.filter(check => !check.ok)));
  assert.equal((await setup.inspect()).ready, true);
  assert.equal(status.hle.checks.find(check => check.id === 'framework').detail, path.join(f.bin, '..', 'framework', 'framework.jar'));
  assert.equal(await findAngle({ bin: f.bin, sdk: '/none', env: { AXRB_HLE_ISOLATE_DEPS: '1' } }), '');
  assert.equal(await findJdk({ env: { AXRB_HLE_ISOLATE_DEPS: '1' }, roots: [[path.join(f.dir, 'nothing'), '.']] }), '');
  const isolated = new HleSetup({ directory: f.dir, runtime: f.runtime, resources: f.resources, env: { AXRB_HLE_ISOLATE_DEPS: '1' }, totalMemory: () => 8 * 1024 ** 3 });
  isolated.env = { AXRB_HLE_ISOLATE_DEPS: '1', AXRB_JDK: path.join(f.dir, 'jdk'), AXRB_VULKAN_LIBRARY: path.join(f.dir, 'vk/libMoltenVK.dylib'), AXRB_ANGLE_DIR: path.join(f.dir, 'angle') };
  status = await isolated.check();
  assert.equal(status.phase, 'ready', JSON.stringify(status.hle.checks.filter(check => !check.ok)));
});
