// Linux build: the Waydroid backend against a fake axrb-waydroid helper
// (tests/fixtures/fake-axrb-waydroid.mjs, run with this Node binary), so these
// tests need neither Linux, Python nor Waydroid.
import test from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs/promises';
import os from 'node:os';
import path from 'node:path';
import { createRequire } from 'node:module';
import { fileURLToPath } from 'node:url';
import { WaydroidCli, WaydroidRuntime, activityComponent, checkResources, compareVersions, gameAssets, linuxResources, normalizeStatus, parseResult, resourceProblem } from '../core/waydroid.mjs';
import { WaydroidSetup } from '../core/waydroid-setup.mjs';
import { checkBackendRequest } from '../core/build-profile.mjs';
import { hostKind, icoPngImages, localDataDirectory, pythonCommand } from '../core/platform.mjs';
import { linuxArtifacts, placeholder, stageLinuxArtifacts } from '../prepare-linux-release.mjs';

const fixtures = fileURLToPath(new URL('./fixtures/', import.meta.url));
const fakeHelper = path.join(fixtures, 'fake-axrb-waydroid.mjs');
const fakeWaydroid = [process.execPath, path.join(fixtures, 'fake-waydroid.mjs')];

async function sandbox(t, extra = {}) {
  const directory = await fs.mkdtemp(path.join(os.tmpdir(), 'axrb-waydroid-'));
  t.after(() => fs.rm(directory, { recursive: true, force: true }));
  const log = path.join(directory, 'calls.jsonl'), stop = path.join(directory, 'stop');
  const env = { ...process.env, FAKE_LOG: log, FAKE_STOP: stop, ...extra };
  const cli = new WaydroidCli({ cli: fakeHelper, interpreter: process.execPath, waydroid: fakeWaydroid, adb: fakeWaydroid, env });
  const calls = async () => (await fs.readFile(log, 'utf8').catch(() => '')).trim().split('\n').filter(Boolean).map(line => JSON.parse(line));
  return { directory, cli, env, calls, stop };
}
async function file(target, content = 'x') {
  await fs.mkdir(path.dirname(target), { recursive: true });
  await fs.writeFile(target, content);
  return target;
}

test('the last JSON line is the result; log lines before it are ignored', () => {
  assert.deepEqual(parseResult('progress\n{"ok": false}\nmore\n{"ok": true, "a": 1}\n\n'), { ok: true, a: 1 });
  assert.equal(parseResult('no json here'), null);
  assert.equal(parseResult('{"ok": true}\n{ broken'), null);
  assert.equal(parseResult('[1, 2]'), null);
});

test('status fields, versions and activities are normalized', () => {
  // The helper's own status format.
  const helper = normalizeStatus({ ok: true, waydroid: '1.6.3', supported: true, initialized: true, gateway: '192.168.240.1', gpus: [],
    system_ota: 'https://waydroid-atv.github.io/ota/a16-qpr2/system', android16: true, bridge_properties: true, bridge: { files: [] },
    session: 'RUNNING', container: 'RUNNING', ip: '192.168.240.112', warning: 'Only the NVIDIA proprietary driver is present' });
  assert.deepEqual(helper, { version: '1.6.3', supported: true, initialized: true, android16: true, image: 'Android 16 (WayDroid-ATV a16-qpr2)',
    session: 'RUNNING', bridge: true, runtime: null, ip: '192.168.240.112', gateway: '192.168.240.1', warning: 'Only the NVIDIA proprietary driver is present' });
  const fresh = normalizeStatus({ ok: true, waydroid: '1.6.3', initialized: false, gateway: '192.168.240.1' });
  assert.equal(fresh.initialized, false); assert.equal(fresh.bridge, null); assert.equal(fresh.android16, null);
  const other = normalizeStatus({ waydroid: '1.6.4', initialized: true, system_ota: 'https://ota.waydro.id/system', android16: false, bridge_properties: false, session: 'STOPPED' });
  assert.equal(other.bridge, false); assert.equal(other.image, 'https://ota.waydro.id/system'); assert.equal(other.android16, false);
  assert.equal(normalizeStatus({ initialized: true, bridge_properties: true, bridge: null }).bridge, false);
  const status = normalizeStatus({ waydroid_version: '1.6.3', initialized: true, image_version: 'LineageOS 23.2', session_state: 'RUNNING',
    bridge_installed: true, runtime_installed: false, container_ip: '192.168.240.112', gateway: '192.168.240.1' });
  assert.deepEqual(status, { version: '1.6.3', supported: true, initialized: true, android16: null, image: 'LineageOS 23.2', session: 'RUNNING',
    bridge: true, runtime: false, ip: '192.168.240.112', gateway: '192.168.240.1', warning: '' });
  const nested = normalizeStatus({ waydroid: { version: '1.5.4' }, bridge: { installed: true }, runtime: { installed: false } });
  assert.equal(nested.version, '1.5.4'); assert.equal(nested.supported, false);
  assert.equal(nested.bridge, true); assert.equal(nested.runtime, false);
  // Fields the helper does not report stay unknown rather than "missing".
  assert.equal(nested.initialized, null);
  assert.equal(compareVersions('1.6.3', '1.6.3'), 0);
  assert.equal(compareVersions('1.10.0', '1.6.3'), 1);
  assert.equal(compareVersions('Waydroid 1.6', '1.6.3'), -1);
  assert.ok(Number.isNaN(compareVersions('', '1.6.3')));
  // The helper requires package/class.
  assert.equal(activityComponent('com.test.game', 'com.test.game.Main'), 'com.test.game/com.test.game.Main');
  assert.equal(activityComponent('com.test.game', '.Main'), 'com.test.game/com.test.game.Main');
  assert.equal(activityComponent('com.test.game', 'com.test.game/.Main'), 'com.test.game/com.test.game.Main');
  assert.equal(activityComponent('com.test.game', 'com.unity3d.player.UnityPlayerActivity'), 'com.test.game/com.unity3d.player.UnityPlayerActivity');
  assert.throws(() => activityComponent('com.test.game', 'com.other/.Main'), /Invalid launch activity/);
  assert.throws(() => activityComponent('com.test.game', '-n evil'), /Invalid launch activity/);
  assert.throws(() => activityComponent('com.test.game', 'com.test.game.Main; reboot'), /Invalid launch activity/);
});

test('status runs the helper and parses its result', async t => {
  const { cli, calls } = await sandbox(t, { FAKE_STATUS: JSON.stringify({ session: 'STOPPED' }) });
  const status = await cli.status();
  assert.equal(status.version, '1.6.3');
  assert.equal(status.session, 'STOPPED');
  assert.equal(status.android16, true);
  assert.equal(status.bridge, true);
  assert.equal(status.gateway, '192.168.240.1');
  assert.deepEqual((await calls()).map(call => call.args), [['status']]);
  assert.deepEqual(await cli.probe(), { installed: true, version: '1.6.3' });
  assert.equal((await cli.probe({ command: cli.adb, args: ['version'] })).installed, true);
  const missing = new WaydroidCli({ cli: fakeHelper, interpreter: process.execPath, waydroid: 'axrb-no-such-waydroid-binary' });
  assert.equal((await missing.probe()).installed, false);
});

test('helper failures surface their error, or the crash output without a result', async t => {
  const failing = await sandbox(t, { FAKE_MODE: 'fail' });
  await assert.rejects(failing.cli.uninstall('com.test.game'), /uninstall failed in the fake helper/);
  const crashing = await sandbox(t, { FAKE_MODE: 'nojson' });
  await assert.rejects(crashing.cli.status(), error => /without a result \(exit code 1\)/.test(error.message) && /Traceback/.test(error.message));
  const absent = new WaydroidCli({ cli: fakeHelper, interpreter: 'axrb-no-such-interpreter' });
  await assert.rejects(absent.status(), /Could not start the Waydroid helper/);
  assert.throws(() => failing.cli.setup({ bridge: '/b', runtimeApk: '/r', image: 'other' }), /replace the Waydroid image/);
  assert.throws(() => failing.cli.install({ packageName: 'com.test.game', apk: '--evil' }), /Invalid APK path/);
});

test('setup passes the bundled bridge, runtime APK and image choice', async t => {
  const { cli, calls } = await sandbox(t);
  await cli.setup({ bridge: '/opt/axrb/digitalis-bridge.tar.gz', runtimeApk: '/opt/axrb/axrb-openxr-runtime.apk', image: 'keep' });
  assert.deepEqual((await calls())[0].args, ['setup', '--bridge', '/opt/axrb/digitalis-bridge.tar.gz', '--runtime-apk', '/opt/axrb/axrb-openxr-runtime.apk', '--image', 'keep']);
});

test('install passes the APK, splits and an asset list of every content file, then removes the list', async t => {
  const { directory, cli, calls } = await sandbox(t);
  const apk = await file(path.join(directory, 'downloads/game-axrb.apk'));
  const split = await file(path.join(directory, 'downloads/split_config.apk'));
  const main = await file(path.join(directory, 'downloads/main.1.com.test.game.obb'), 'main obb');
  const extra = await file(path.join(directory, 'elsewhere/extra.bin'), 'extra');
  const save = await file(path.join(directory, 'downloads/save.dat'), 'save');
  const output = [];
  const runtime = new WaydroidRuntime(directory, {}, text => output.push(text), { cli, stagingDirectory: path.join(directory, 'staging') });
  const game = { id: 'local:com.test.game', package: 'com.test.game', apk, files: [
    { kind: 'split', path: split, name: 'split_config.apk' },
    { kind: 'obb', path: main, name: 'main.1.com.test.game.obb' },
    { kind: 'asset', path: extra, name: 'extra.bin', destination: 'Android/obb/com.test.game/data/extra.bin' },
    { kind: 'asset', path: save, name: 'save.dat', destination: 'Android/data/com.test.game/files/save.dat' }] };
  const stages = [];
  await runtime.install(game, stage => stages.push(stage));
  const [call] = await calls();
  const list = path.join(directory, 'staging/com.test.game.assets');
  assert.deepEqual(call.args, ['install', '--package', 'com.test.game', '--apk', apk, '--split', split, '--assets', list]);
  assert.deepEqual(call.assets, [
    ['Android/obb/com.test.game/main.1.com.test.game.obb', main],
    ['Android/obb/com.test.game/data/extra.bin', extra],
    ['Android/data/com.test.game/files/save.dat', save]]);
  await assert.rejects(fs.access(list));
  assert.deepEqual(stages, ['Preparing content files', 'Installing in Waydroid']);
  assert.ok(output.some(text => /install: starting/.test(text)));
  assert.throws(() => gameAssets({ package: 'com.test.game', files: [{ kind: 'asset', path: extra, destination: 'Android/obb/com.other/x.bin' }] }));
  await assert.rejects(runtime.install({ ...game, files: [{ kind: 'obb', path: path.join(directory, 'gone.obb'), name: 'gone.obb' }] }), /Content file is missing/);
  // Sources stay where the library keeps them.
  assert.equal(await fs.readFile(main, 'utf8'), 'main obb');
  await assert.rejects(runtime.install({ ...game, apk: path.join(directory, 'missing.apk') }), /APK is missing/);
});

test('a game without content files installs without an asset list; uninstall protects the runtime', async t => {
  const { directory, cli, calls } = await sandbox(t);
  const apk = await file(path.join(directory, 'game.apk'));
  const runtime = new WaydroidRuntime(directory, {}, () => {}, { cli });
  assert.deepEqual(gameAssets({ package: 'com.test.game', files: [] }), []);
  await runtime.install({ package: 'com.test.game', apk });
  await runtime.uninstall({ package: 'com.test.game' });
  await assert.rejects(runtime.uninstall({ package: 'com.axrb.openxrruntime' }), /cannot be uninstalled/);
  assert.deepEqual((await calls()).map(call => call.args), [['install', '--package', 'com.test.game', '--apk', apk], ['uninstall', '--package', 'com.test.game']]);
  assert.equal(await runtime.installed(), null);
  assert.equal(runtime.emulatorEnabled, false);
});

test('launch forwards package, activity, host, title and log folder, and Stop ends it', async t => {
  const { directory, cli, calls } = await sandbox(t);
  const host = path.join(directory, 'axrb-host');
  const runtime = new WaydroidRuntime(directory, {}, () => {}, { cli, resources: { host }, logDirectory: path.join(directory, 'logs') });
  const exited = new Promise(resolve => runtime.launch({ id: 'meta:1', package: 'com.test.game', activity: 'com.test.game.Main', name: 'Test\nGame' }, (code, detail) => resolve({ code, detail }), {}, { sessionId: '0123abcd' }));
  assert.ok(runtime.child);
  assert.equal(runtime.game, 'meta:1');
  assert.throws(() => runtime.launch({ package: 'com.test.game', activity: 'com.test.game.Main' }, () => {}), /already running/);
  await assert.rejects(runtime.install({ package: 'com.test.game', apk: host }), /Close the running game/);
  await new Promise(resolve => setTimeout(resolve, 200));
  await runtime.stop();
  assert.deepEqual(await exited, { code: 0, detail: 'Session ended: game exited.' });
  assert.equal(runtime.child, null);
  assert.equal(runtime.game, null);
  const recorded = (await calls()).map(call => call.args);
  assert.deepEqual(recorded[0], ['run', '--package', 'com.test.game', '--activity', 'com.test.game/com.test.game.Main', '--host', host, '--title', 'Test Game', '--log-dir', path.join(directory, 'logs')]);
  assert.deepEqual(recorded[1], ['stop', '--package', 'com.test.game']);
  await runtime.stop();
});

test('a failed game session reports the helper error with a nonzero code', async t => {
  const { directory, cli, stop } = await sandbox(t, { FAKE_MODE: 'gamefail' });
  await fs.writeFile(stop, 'now');
  const runtime = new WaydroidRuntime(directory, {}, () => {}, { cli, resources: { host: '/opt/axrb/axrb-host' } });
  const result = await new Promise(resolve => runtime.launch({ id: 'x', package: 'com.test.game', activity: 'com.test.game/.Main' }, (code, detail) => resolve({ code, detail })));
  assert.deepEqual(result, { code: 1, detail: 'The host bridge did not start; is an OpenXR runtime with a headset running?' });
  assert.equal(runtime.child, null);
  const host = await sandbox(t, { FAKE_MODE: 'hostfail' });
  await fs.writeFile(host.stop, 'now');
  const hostRuntime = new WaydroidRuntime(host.directory, {}, () => {}, { cli: host.cli, resources: { host: '/opt/axrb/axrb-host' } });
  const ended = await new Promise(resolve => hostRuntime.launch({ id: 'x', package: 'com.test.game', activity: 'com.test.game.Main' }, (code, detail) => resolve({ code, detail })));
  assert.equal(ended.code, 3);
  assert.match(ended.detail, /host bridge exited with code 3.*Logs: \/tmp\/axrb-logs/);
});

test('resources: packaged and source layouts, placeholders and missing files', async t => {
  assert.deepEqual(linuxResources({ packaged: true, resourcesPath: '/opt/AXRB/resources', env: {} }), {
    cli: path.join('/opt/AXRB/resources', 'linux/axrb-waydroid'), host: path.join('/opt/AXRB/resources', 'linux/axrb-host'),
    bridge: path.join('/opt/AXRB/resources', 'linux/digitalis-bridge.tar.gz'), runtimeApk: path.join('/opt/AXRB/resources', 'linux/axrb-openxr-runtime.apk') });
  const source = linuxResources({ root: '/src', env: { AXRB_LINUX_HOST: '/custom/axrb-host' } });
  assert.equal(source.cli, path.join('/src', 'scripts/linux/axrb-waydroid'));
  assert.equal(source.host, '/custom/axrb-host');
  assert.equal(source.bridge, path.join('/src', 'out/linux/digitalis-bridge.tar.gz'));
  const { directory } = await sandbox(t);
  const items = linuxArtifacts(directory, {});
  const resources = {
    cli: await file(path.join(directory, 'cli'), placeholder(items[0])),
    host: await file(path.join(directory, 'host'), '\x7fELF real binary'),
    bridge: await file(path.join(directory, 'bridge'), ''),
    runtimeApk: path.join(directory, 'missing.apk'),
  };
  const checked = await checkResources(resources);
  assert.deepEqual(Object.fromEntries(Object.entries(checked).map(([key, value]) => [key, value.state])), { cli: 'placeholder', host: 'ok', bridge: 'empty', runtimeApk: 'missing' });
  assert.equal(resourceProblem(checked, ['host']), '');
  assert.match(resourceProblem(checked, ['cli', 'runtimeApk']), /Waydroid helper \(axrb-waydroid\) \(placeholder\), AXRB OpenXR runtime APK \(missing\)/);
});

test('the release stages real Linux artifacts and placeholders only for absent ones', async t => {
  const { directory } = await sandbox(t);
  const root = path.join(directory, 'repo');
  await file(path.join(root, 'scripts/linux/axrb-waydroid'), '#!/usr/bin/env python3\nprint("{}")\n');
  await file(path.join(root, 'out/host-linux/axrb-host'), '\x7fELF host');
  // A stale placeholder in the repository is not mistaken for the artifact.
  await file(path.join(root, 'out/linux/axrb-openxr-runtime.apk'), placeholder({ name: 'axrb-openxr-runtime.apk', kind: 'data' }));
  const bridge = await file(path.join(directory, 'custom/bridge.tar.gz'), 'tar');
  const staged = path.join(directory, 'staged');
  const report = await stageLinuxArtifacts(root, staged, { env: { AXRB_DIGITALIS_BRIDGE: bridge } });
  assert.deepEqual(report.map(item => [item.name, item.placeholder]), [['axrb-waydroid', false], ['axrb-host', false], ['digitalis-bridge.tar.gz', false], ['axrb-openxr-runtime.apk', true]]);
  assert.equal(report[1].from, path.join(root, 'out/host-linux/axrb-host'));
  assert.equal(await fs.readFile(path.join(staged, 'digitalis-bridge.tar.gz'), 'utf8'), 'tar');
  const checked = await checkResources({ cli: path.join(staged, 'axrb-waydroid'), runtimeApk: path.join(staged, 'axrb-openxr-runtime.apk') });
  assert.equal(checked.cli.state, 'ok');
  assert.equal(checked.runtimeApk.state, 'placeholder');
  if (process.platform !== 'win32') assert.equal((await fs.stat(path.join(staged, 'axrb-waydroid'))).mode & 0o777, 0o755);
  await assert.rejects(stageLinuxArtifacts(root, staged, { env: { AXRB_DIGITALIS_BRIDGE: bridge, AXRB_REQUIRE_LINUX_ARTIFACTS: '1' } }), /axrb-openxr-runtime.apk not found/);
  await assert.rejects(stageLinuxArtifacts(root, staged, { env: { AXRB_LINUX_HOST: path.join(directory, 'nope') } }), /AXRB_LINUX_HOST points at/);
});

test('a placeholder helper answers like a failed helper', async t => {
  const { directory } = await sandbox(t);
  const text = placeholder({ name: 'axrb-waydroid', kind: 'python' });
  assert.match(text, /^#!\/usr\/bin\/env python3\n# AXRB-PLACEHOLDER/);
  assert.match(text, /"ok": False/);
  assert.match(placeholder({ name: 'axrb-host', kind: 'shell' }), /^#!\/bin\/sh\n# AXRB-PLACEHOLDER.*\nexit 1\n$/s);
  void directory;
});

function setupOptions(directory, cli, extra = {}) {
  const runtime = { settings: { downloadDir: path.join(directory, 'downloads') } };
  const saved = [];
  const resources = { cli: fakeHelper, host: path.join(directory, 'res/axrb-host'), bridge: path.join(directory, 'res/digitalis-bridge.tar.gz'), runtimeApk: path.join(directory, 'res/axrb-openxr-runtime.apk') };
  return { saved, options: { directory: path.join(directory, 'runtime'), runtime, cli, resources, select: async () => {}, save: async value => { saved.push(value); },
    changed: () => {}, totalMemory: () => 16 * 1024 ** 3, env: { WAYLAND_DISPLAY: 'wayland-0' }, ...extra } };
}
async function waitFor(predicate) {
  const deadline = Date.now() + 10000;
  while (!predicate()) { if (Date.now() > deadline) throw new Error('timed out'); await new Promise(resolve => setTimeout(resolve, 20)); }
}

test('setup: missing or old Waydroid explains how to install it', async t => {
  const { directory, env } = await sandbox(t);
  const noAdb = new WaydroidCli({ cli: fakeHelper, interpreter: process.execPath, waydroid: fakeWaydroid, adb: 'axrb-no-such-adb-binary', env });
  const adbSetup = new WaydroidSetup(setupOptions(directory, noAdb).options);
  assert.equal((await adbSetup.check()).phase, 'waydroid-missing');
  assert.equal(adbSetup.status.waydroid.adb, false);
  assert.equal(adbSetup.status.waydroid.installed, true);
  assert.ok(adbSetup.status.installHelp.every(item => /adb|android-tools/.test(item.command)));
  const missing = new WaydroidCli({ cli: fakeHelper, interpreter: process.execPath, waydroid: 'axrb-no-such-waydroid-binary', adb: fakeWaydroid, env });
  const setup = new WaydroidSetup(setupOptions(directory, missing).options);
  assert.equal((await setup.check()).phase, 'waydroid-missing');
  assert.ok(setup.status.installHelp.some(item => item.distro.includes('Ubuntu') && /repo\.waydro\.id/.test(item.command)));
  await assert.rejects(setup.start({ runtimeDirectory: path.join(directory, 'runtime'), downloadDirectory: path.join(directory, 'downloads') }), /Install Waydroid first/);
  const old = await sandbox(t, { FAKE_WAYDROID_VERSION: '1.4.2', FAKE_STATUS: JSON.stringify({ waydroid: '1.4.2', supported: false }) });
  const oldSetup = new WaydroidSetup(setupOptions(old.directory, old.cli).options);
  const status = await oldSetup.check();
  assert.equal(status.phase, 'waydroid-old');
  assert.equal(status.waydroid.version, '1.4.2');
  assert.equal(status.minimumWaydroid, '1.6.3');
});

test('setup: replacing an existing image needs confirmation, then installs bridge and runtime from copies', async t => {
  const { directory, cli, calls } = await sandbox(t, { FAKE_STATUS: JSON.stringify({ bridge: null, bridge_properties: false }) });
  const { options, saved } = setupOptions(directory, cli);
  for (const name of ['axrb-host', 'digitalis-bridge.tar.gz', 'axrb-openxr-runtime.apk']) await file(path.join(directory, 'res', name), name);
  const setup = new WaydroidSetup(options);
  const checked = await setup.check();
  assert.equal(checked.phase, 'install');
  assert.equal(checked.backend, 'waydroid');
  assert.equal(checked.waydroid.initialized, true);
  assert.equal(checked.waydroid.wayland, true);
  const request = { runtimeDirectory: path.join(directory, 'runtime'), downloadDirectory: path.join(directory, 'games') };
  await assert.rejects(setup.start({ ...request, image: 'a16' }), /Confirm that the existing Waydroid image/);
  await assert.rejects(setup.start({ ...request, runtimeDirectory: 'relative' }), /absolute runtime data folder/);
  const started = await setup.start({ ...request, image: 'a16', confirmReplace: true });
  assert.equal(started.phase, 'setup');
  assert.equal(started.active, true);
  await setup.task;
  const setupCall = (await calls()).find(call => call.args[0] === 'setup').args;
  const staging = path.join(directory, 'runtime/waydroid-staging/setup');
  assert.deepEqual(setupCall, ['setup', '--bridge', path.join(staging, 'digitalis-bridge.tar.gz'), '--runtime-apk', path.join(staging, 'axrb-openxr-runtime.apk'), '--image', 'a16']);
  await assert.rejects(fs.access(staging));
  assert.deepEqual(saved, [path.join(directory, 'runtime')]);
  assert.equal(options.runtime.settings.downloadDir, path.join(directory, 'games'));
  assert.ok(setup.status.logs.some(line => /setup: starting/.test(line)));
  // The fake still reports the bridge missing, so setup is not ready.
  assert.equal(setup.status.phase, 'install');
  assert.ok(JSON.parse(await fs.readFile(path.join(directory, 'runtime/waydroid-setup.json'), 'utf8')).setupAt);
});

test('setup: a completed setup is ready while Waydroid reports nothing missing', async t => {
  const { directory, cli } = await sandbox(t);
  const { options } = setupOptions(directory, cli);
  await file(path.join(directory, 'runtime/waydroid-setup.json'), '{"image":"a16"}');
  const setup = new WaydroidSetup(options);
  assert.equal((await setup.check()).phase, 'ready');
  assert.deepEqual(await setup.inspect(), { ready: true });
});

test('setup: a failed helper run leaves an error and placeholder files block setup', async t => {
  const { directory, cli } = await sandbox(t);
  const { options } = setupOptions(directory, cli);
  const items = linuxArtifacts(directory, {});
  await file(options.resources.bridge, placeholder(items[2]));
  await file(options.resources.runtimeApk, 'apk');
  const setup = new WaydroidSetup(options);
  await setup.check();
  assert.equal(setup.status.waydroid.resources.bridge.state, 'placeholder');
  await assert.rejects(setup.start({ runtimeDirectory: path.join(directory, 'runtime'), downloadDirectory: path.join(directory, 'games'), image: 'keep' }), /Digitalis bridge archive \(placeholder\)/);
  await file(options.resources.bridge, 'tar');
  const failing = await sandbox(t, { FAKE_MODE: 'fail' });
  const failingSetup = new WaydroidSetup({ ...options, cli: failing.cli });
  // The helper fails status too, so its error is reported and setup can still run.
  await failingSetup.check();
  assert.match(failingSetup.status.waydroid.helperError, /status failed/);
  await failingSetup.start({ runtimeDirectory: path.join(directory, 'runtime'), downloadDirectory: path.join(directory, 'games'), image: 'a16', confirmReplace: true });
  await waitFor(() => !failingSetup.status.active);
  assert.equal(failingSetup.status.phase, 'error');
  assert.match(failingSetup.status.error, /setup failed in the fake helper/);
});

test('Linux requests: install and uninstall allowed, emulator and Windows-only features refused', () => {
  for (const name of ['install', 'uninstall', 'import', 'patch']) assert.doesNotThrow(() => checkBackendRequest(name, [], false, { waydroid: true }));
  assert.doesNotThrow(() => checkBackendRequest('play', ['id', 'waydroid'], false, { waydroid: true }));
  assert.doesNotThrow(() => checkBackendRequest('play', ['id'], false, { waydroid: true }));
  for (const backend of ['direct', 'android', 'quest-bridge']) assert.throws(() => checkBackendRequest('play', ['id', backend], false, { waydroid: true }), /not available in the Linux build/);
  for (const name of ['startAndroid', 'stopAndroid', 'permissions', 'setPermission', 'storage', 'setupResume', 'chooseSetupArchives']) assert.throws(() => checkBackendRequest(name, [], false, { waydroid: true }), /disabled/);
  for (const name of ['questDevices', 'questGames', 'questImport', 'debloat']) assert.throws(() => checkBackendRequest(name, [], false, { waydroid: true }), /Linux build/);
  // Without the option the Windows rules are unchanged.
  assert.throws(() => checkBackendRequest('install', [], false), /disabled/);
  assert.throws(() => checkBackendRequest('play', ['id', 'waydroid'], false), /disabled/);
});

test('platform helpers keep Windows defaults and use XDG paths on Linux', async () => {
  // macOS is its own host (the HLE runtime); every other platform stays Windows.
  assert.equal(hostKind('win32'), 'windows'); assert.equal(hostKind('linux'), 'linux'); assert.equal(hostKind('darwin'), 'macos'); assert.equal(hostKind('freebsd'), 'windows');
  assert.equal(pythonCommand('win32'), 'python'); assert.equal(pythonCommand('linux'), 'python3'); assert.equal(pythonCommand('darwin'), 'python3');
  assert.equal(localDataDirectory('darwin', {}, '/Users/a'), path.normalize('/Users/a/Library/Application Support'));
  assert.equal(localDataDirectory('win32', { LOCALAPPDATA: 'C:\\Users\\a\\AppData\\Local' }), 'C:\\Users\\a\\AppData\\Local');
  assert.equal(localDataDirectory('linux', { XDG_DATA_HOME: '/data/home' }, '/home/a'), '/data/home');
  assert.equal(localDataDirectory('linux', { XDG_DATA_HOME: 'relative' }, '/home/a'), path.join('/home/a', '.local/share'));
  const icons = icoPngImages(await fs.readFile(new URL('../assets/axrb.ico', import.meta.url)));
  assert.equal(icons[0].size, 256);
  assert.ok(icons.every(icon => icon.png.subarray(1, 4).toString() === 'PNG'));
});

test('the Linux package keeps the Emulatorless identity and ships AppImage and deb for x64', async () => {
  const require = createRequire(import.meta.url);
  const config = require('../electron-builder.linux.cjs');
  const pkg = JSON.parse(await fs.readFile(new URL('../package.json', import.meta.url)));
  assert.equal(config.appId, 'org.axrb.emulatorless');
  assert.equal(config.productName, 'AXRB-Emulatorless');
  assert.equal(config.publish, null);
  assert.deepEqual(config.files, pkg.build.files);
  assert.deepEqual(config.linux.target, [{ target: 'AppImage', arch: ['x64'] }, { target: 'deb', arch: ['x64'] }]);
  assert.equal(config.beforePack, null);
  assert.equal(config.afterPack, './verify-linux-release.cjs');
  assert.deepEqual(config.extraResources, [{ from: '../out/distribution/linux/resources', to: '.' }]);
  assert.ok(config.deb.depends.includes('python3'));
  for (const key of ['win', 'nsis', 'portable']) assert.equal(config[key], undefined);
  // The Windows configuration is untouched.
  assert.equal(pkg.build.beforePack, './prepare-builder.cjs');
  assert.equal(pkg.build.linux, undefined);
});
