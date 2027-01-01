// Steam Frame build (docs/steam_frame.md): APK reading without aapt2, the
// compatibility-layer injection, Steam's VDF files and shortcuts, and the
// Lepton install/launch/uninstall flow against a fake home, Steam, Lepton
// and podman.
import test from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs/promises';
import os from 'node:os';
import path from 'node:path';
import { EventEmitter } from 'node:events';
import { execFile } from 'node:child_process';
import { promisify } from 'node:util';
import { createRequire } from 'node:module';
import { fileURLToPath } from 'node:url';
import { crc32 } from 'node:zlib';
import yauzl from 'yauzl';
import { inspectApk, parseAxml } from '../core/apk-reader.mjs';
import { injectFiles, readCentralDirectory } from '../core/apk-inject.mjs';
import { BINARY, emptyShortcuts, listShortcuts, parseBinaryVdf, parseTextVdf, removeShortcuts, serializeBinaryVdf, shortcutAppId, shortcutGameId, upsertShortcut } from '../core/steam-vdf.mjs';
import { COMPAT_LAYER, FrameRuntime, FrameSetup, FrameSteam, checkSpaceFree, containerName, frameResources, installPaths, launchScript, withLauncherEntry } from '../core/frame.mjs';
import { hostVariant, osReleaseId } from '../core/platform.mjs';
import { checkBackendRequest } from '../core/build-profile.mjs';
import { stageCompatLayer } from '../prepare-frame-release.mjs';
import { T, buildArsc, questManifest, writeZip } from './fixtures/apk-fixture.mjs';

const exec = promisify(execFile);
const PNG = Buffer.from('89504e470d0a1a0a0000000d49484452000000010000000108060000001f15c4890000000d4944415478da63f8ffff3f0005fe02fea7d6a0a80000000049454e44ae426082', 'hex');

async function temp(t) {
  const directory = await fs.mkdtemp(path.join(os.tmpdir(), 'axrb-frame-'));
  t.after(() => fs.rm(directory, { recursive: true, force: true }));
  return directory;
}
async function file(target, content = 'x', mode) {
  await fs.mkdir(path.dirname(target), { recursive: true });
  await fs.writeFile(target, content);
  if (mode) await fs.chmod(target, mode);
  return target;
}
function zipEntries(apk) {
  return new Promise((resolve, reject) => yauzl.open(apk, { lazyEntries: true }, (error, zip) => {
    if (error) { reject(error); return; }
    const entries = new Map();
    zip.on('entry', entry => {
      zip.openReadStream(entry, async (err, stream) => {
        if (err) { reject(err); return; }
        const chunks = []; for await (const chunk of stream) chunks.push(chunk);
        entries.set(entry.fileName, { data: Buffer.concat(chunks), entry });
        zip.readEntry();
      });
    });
    zip.on('end', () => resolve(entries)); zip.on('error', reject);
    zip.readEntry();
  }));
}
// A Quest-style APK with a resource label and density icons.
async function questApk(target, options = {}) {
  const arsc = buildArsc([
    { id: 1, name: 'mipmap', entries: [{ key: 'app_icon', configs: [{ density: 160, value: 'res/mipmap-mdpi/app_icon.png' }, { density: 640, value: 'res/mipmap-xxxhdpi/app_icon.png' }, { density: 0xfffe, value: 'res/mipmap-anydpi/app_icon.xml' }] }] },
    { id: 2, name: 'string', entries: [{ key: 'app_name', configs: [{ value: 'Resource Title' }, { language: 'de', value: 'Ressourcentitel' }] }] },
  ]);
  await fs.mkdir(path.dirname(target), { recursive: true });
  await writeZip(target, [
    ['AndroidManifest.xml', questManifest({ label: { type: T.REFERENCE, value: 0x7f020000 }, icon: 0x7f010000, ...options.manifest })],
    ['resources.arsc', arsc, false],
    ['res/mipmap-mdpi/app_icon.png', Buffer.concat([PNG, Buffer.from('mdpi')])],
    ['res/mipmap-xxxhdpi/app_icon.png', PNG],
    ['res/mipmap-anydpi/app_icon.xml', '<adaptive-icon/>'],
    ['lib/arm64-v8a/libgame.so', 'elf'],
    ...(options.entries || []),
  ]);
  return target;
}

// --- platform ----------------------------------------------------------------------

test('the Steam Frame is ARM64 SteamOS, or AXRB_PLATFORM=frame', () => {
  const steamos = 'NAME="SteamOS"\nID=steamos\nID_LIKE=arch\n';
  assert.equal(osReleaseId(steamos), 'steamos');
  assert.equal(osReleaseId('ID="ubuntu"'), 'ubuntu');
  assert.equal(hostVariant({ platform: 'linux', arch: 'arm64', env: {}, osRelease: steamos }), 'frame');
  assert.equal(hostVariant({ platform: 'linux', arch: 'x64', env: {}, osRelease: steamos }), 'linux');
  assert.equal(hostVariant({ platform: 'linux', arch: 'arm64', env: {}, osRelease: 'ID=ubuntu' }), 'linux');
  assert.equal(hostVariant({ platform: 'linux', arch: 'arm64', env: { AXRB_PLATFORM: 'linux' }, osRelease: steamos }), 'linux');
  assert.equal(hostVariant({ platform: 'linux', arch: 'x64', env: { AXRB_PLATFORM: 'frame' }, osRelease: '' }), 'frame');
  assert.equal(hostVariant({ platform: 'win32', arch: 'x64', env: {} }), 'windows');
  for (const name of ['install', 'uninstall', 'patch']) assert.doesNotThrow(() => checkBackendRequest(name, [], false, { frame: true }));
  assert.doesNotThrow(() => checkBackendRequest('play', ['id', 'frame'], false, { frame: true }));
  for (const backend of ['waydroid', 'direct', 'android']) assert.throws(() => checkBackendRequest('play', ['id', backend], false, { frame: true }), /Linux build/);
  assert.throws(() => checkBackendRequest('questImport', [], false, { frame: true }));
});

// --- APK reader ----------------------------------------------------------------------

test('the JavaScript APK reader reads package, version, resource label, VR activity and the densest PNG icon', async t => {
  const directory = await temp(t);
  const apk = await questApk(path.join(directory, 'game.apk'));
  const result = await inspectApk(apk);
  assert.deepEqual({ ...result, image: result.image.slice(0, 22) }, { package: 'com.test.game', activity: 'com.test.game/com.unity3d.player.UnityPlayerActivity', split: '',
    versionCode: '42', name: 'Resource Title', version: '1.2.3', image: 'data:image/png;base64,', patched: false, nativeAbis: ['arm64-v8a'] });
  // The xxxhdpi PNG, not the mdpi one or the adaptive XML.
  assert.equal(Buffer.from(result.image.slice(22), 'base64').toString('hex'), PNG.toString('hex'));
});

test('activity rules match inspect_apk.py: LAUNCHER first, then INFO, LAUNCHER, VR among enabled exported ones', async t => {
  const directory = await temp(t);
  const read = async (activities, extra = {}) => (await inspectApk(await writeZipApk(directory, questManifest({ activities, ...extra })))).activity;
  let counter = 0;
  async function writeZipApk(dir, manifest) { const target = path.join(dir, `a${counter++}.apk`); await writeZip(target, [['AndroidManifest.xml', manifest]]); return target; }
  assert.equal(await read([{ name: '.Vr', category: 'com.oculus.intent.category.VR' }, { name: '.Launcher', category: 'android.intent.category.LAUNCHER' }]), 'com.test.game/com.test.game.Launcher');
  assert.equal(await read([{ name: 'Vr', category: 'com.oculus.intent.category.VR' }, { name: 'com.x.Info', category: 'android.intent.category.INFO' }]), 'com.test.game/com.x.Info');
  assert.equal(await read([{ name: 'Vr', category: 'com.oculus.intent.category.VR' }]), 'com.test.game/com.test.game.Vr');
  await assert.rejects(read([{ name: '.Vr', category: 'com.oculus.intent.category.VR', exported: false }]), /launchable/);
  // Obfuscated manifests drop attribute names; the resource ids still identify them.
  assert.equal(await read(undefined, { obfuscate: true, utf8: true }), 'com.test.game/com.unity3d.player.UnityPlayerActivity');
  // A literal label is used as is (aapt2's badging falls back to the package).
  const literal = await inspectApk(await writeZipApk(directory, questManifest()));
  assert.equal(literal.name, 'Test Game');
  const split = await writeZipApk(directory, questManifest({ split: 'config.arm64_v8a', activities: [] }));
  await assert.rejects(inspectApk(split), /launchable/);
  assert.equal((await inspectApk(split, { allowSplit: true })).split, 'config.arm64_v8a');
  assert.throws(() => parseAxml(Buffer.from('<manifest/>')), /binary XML/);
});

// Real APKs on this machine, read by both aapt2 (Windows, the staged
// inspect_apk.py) and the JavaScript reader.
const repo = fileURLToPath(new URL('../../', import.meta.url));
const realApks = ['D:/AXRB-gles/app/glestest.apk', path.join(repo, 'out/linux/axrb-openxr-runtime.apk'),
  ...['28679538058299918/34155698877350448/base.apk', 'imports/3aa4a4e4-2d30-4810-9f6b-195fcde7e327/base.apk', 'imports/a62ca1ab-193f-458e-99e3-75bd5cd98164/base.apk',
    'imports/a62ca1ab-193f-458e-99e3-75bd5cd98164/axrb-patched/base-axrb.apk'].map(name => path.join(os.homedir(), 'Downloads/AXRB-Emulatorless', name))];
const stagedInspector = path.join(repo, 'out/distribution/resources/runtime/launcher/inspect_apk.py');
test('the JavaScript APK reader agrees with aapt2 on real APKs', async t => {
  const present = [];
  for (const apk of realApks) if (await fs.access(apk).then(() => true, () => false)) present.push(apk);
  if (process.platform !== 'win32' || !present.length || !await fs.access(stagedInspector).then(() => true, () => false)) { t.skip('needs Windows, the staged aapt2 reader and real APKs'); return; }
  for (const apk of present) {
    let expected;
    try { expected = JSON.parse((await exec('python', [stagedInspector, '--apk', apk, '--allow-split'], { maxBuffer: 64 << 20 })).stdout); }
    catch (error) { await assert.rejects(inspectApk(apk, { allowSplit: true }), /launchable/, apk); continue; }
    const actual = await inspectApk(apk, { allowSplit: true });
    for (const key of ['package', 'activity', 'split', 'versionCode', 'version', 'patched', 'nativeAbis']) assert.deepEqual(actual[key], expected[key], `${apk}: ${key}`);
    // Where aapt2 names no resource label, it reports the package; the reader
    // reports a literal label. Where aapt2's icon is an adaptive XML, the
    // reader still finds a PNG density.
    if (expected.name !== expected.package) assert.equal(actual.name, expected.name, `${apk}: name`);
    if (expected.image) assert.equal(actual.image, expected.image, `${apk}: image`);
  }
});

// --- compatibility layer injection ---------------------------------------------------

test('injecting files keeps every entry, aligns the library, and drops a signing block', async t => {
  const directory = await temp(t);
  const plain = await questApk(path.join(directory, 'plain.apk'));
  // Simulate a v2 signature: a signing block between the entries and the directory.
  const bytes = await fs.readFile(plain);
  const { cdOffset } = await readCentralDirectory(plain);
  // size (u64), id-value pairs, size again, magic; size counts what follows the first field.
  const sizeField = Buffer.alloc(8); sizeField.writeBigUInt64LE(8n + 8n + 16n);
  const signedBlock = Buffer.concat([sizeField, Buffer.alloc(8, 1), sizeField, Buffer.from('APK Sig Block 42', 'latin1')]);
  const eocd = bytes.lastIndexOf(Buffer.from([0x50, 0x4b, 0x05, 0x06]));
  const directoryBytes = bytes.subarray(cdOffset, eocd);
  const end = Buffer.from(bytes.subarray(eocd));
  end.writeUInt32LE(cdOffset + signedBlock.length, 16);
  const signed = path.join(directory, 'signed.apk');
  await fs.writeFile(signed, Buffer.concat([bytes.subarray(0, cdOffset), signedBlock, directoryBytes, end]));
  assert.equal((await readCentralDirectory(signed)).dataEnd, cdOffset);
  const output = path.join(directory, 'injected.apk');
  const library = Buffer.from('\x7fELF compat layer');
  await injectFiles(signed, output, [{ name: COMPAT_LAYER.library, data: library, align: 4096 }, { name: COMPAT_LAYER.manifest, data: Buffer.from('{"api_layer":{}}') }]);
  const before = await zipEntries(plain), after = await zipEntries(output);
  for (const [name, { data }] of before) assert.ok(after.get(name).data.equals(data), name);
  assert.ok(after.get(COMPAT_LAYER.library).data.equals(library));
  assert.equal(after.get(COMPAT_LAYER.manifest).data.toString(), '{"api_layer":{}}');
  const libraryEntry = after.get(COMPAT_LAYER.library).entry;
  assert.equal(libraryEntry.compressionMethod, 0);
  const result = await fs.readFile(output);
  const dataStart = libraryEntry.relativeOffsetOfLocalHeader + 30 + result.readUInt16LE(libraryEntry.relativeOffsetOfLocalHeader + 26) + result.readUInt16LE(libraryEntry.relativeOffsetOfLocalHeader + 28);
  assert.equal(dataStart % 4096, 0);
  assert.ok(!result.includes(Buffer.from('APK Sig Block 42', 'latin1')));
  // Still a readable APK, and injecting again replaces rather than duplicates.
  assert.equal((await inspectApk(output)).package, 'com.test.game');
  const twice = path.join(directory, 'twice.apk');
  await injectFiles(output, twice, [{ name: COMPAT_LAYER.manifest, data: Buffer.from('{}') }]);
  const names = (await readCentralDirectory(twice)).records.map(record => record.name);
  assert.equal(names.filter(name => name === COMPAT_LAYER.manifest).length, 1);
  assert.equal((await zipEntries(twice)).get(COMPAT_LAYER.manifest).data.toString(), '{}');
});

// --- VDF ----------------------------------------------------------------------------------

function binaryFixture() {
  const parts = [];
  const cstr = value => Buffer.concat([Buffer.isBuffer(value) ? value : Buffer.from(value, 'utf8'), Buffer.from([0])]);
  const node = (type, key, value) => parts.push(Buffer.from([type]), cstr(key), value);
  const int = (n, bytes = 4) => { const b = Buffer.alloc(bytes); bytes === 4 ? b.writeInt32LE(n) : b.writeBigUInt64LE(BigInt(n)); return b; };
  node(BINARY.MAP, 'shortcuts', Buffer.alloc(0));
  node(BINARY.MAP, '0', Buffer.alloc(0));
  node(BINARY.INT32, 'appid', int(-1234567890));
  node(BINARY.STRING, 'AppName', cstr('Someone Else\u2019s Game'));
  node(BINARY.STRING, 'Exe', cstr('"/usr/bin/other"'));
  node(BINARY.STRING, 'LaunchOptions', cstr(Buffer.from([0x66, 0xff, 0x6f]))); // not UTF-8
  node(BINARY.FLOAT32, 'Rating', Buffer.from([0x00, 0x00, 0xc0, 0x7f])); // NaN payload
  node(BINARY.UINT64, 'Big', int(2n ** 63n + 5n, 8));
  const i64 = Buffer.alloc(8); i64.writeBigInt64LE(-7n); node(BINARY.INT64, 'Small', i64);
  node(BINARY.POINTER, 'Pointer', int(77));
  node(BINARY.COLOR, 'Color', int(0x11223344));
  node(BINARY.MAP, 'tags', Buffer.alloc(0));
  node(BINARY.STRING, '0', cstr('favorite'));
  parts.push(Buffer.from([BINARY.END])); // tags
  parts.push(Buffer.from([BINARY.END])); // 0
  parts.push(Buffer.from([BINARY.END])); // shortcuts
  parts.push(Buffer.from([BINARY.END])); // root
  return Buffer.concat(parts);
}

test('shortcuts.vdf round-trips byte for byte, including binary fields, and refuses unknown types', () => {
  const original = binaryFixture();
  const parsed = parseBinaryVdf(original);
  assert.ok(serializeBinaryVdf(parsed).equals(original));
  const entry = parsed.nodes[0].value[0].value;
  assert.equal(entry.find(n => n.key === 'appid').value, -1234567890);
  assert.ok(Buffer.isBuffer(entry.find(n => n.key === 'LaunchOptions').value));
  assert.equal(entry.find(n => n.key === 'Big').value, 2n ** 63n + 5n);
  assert.equal(entry.find(n => n.key === 'Small').value, -7n);
  const unknown = Buffer.from(original); unknown[unknown.indexOf(Buffer.from('Pointer')) - 1] = 0x05;
  assert.throws(() => parseBinaryVdf(unknown), /unknown type 0x5/);
  assert.throws(() => parseBinaryVdf(original.subarray(0, original.length - 3)), /truncated/);
  assert.ok(serializeBinaryVdf(emptyShortcuts()).equals(Buffer.from([0x00, ...Buffer.from('shortcuts'), 0, 0x08, 0x08])));
});

test('our shortcut is added, updated and removed without touching other entries', () => {
  const original = binaryFixture();
  const vdf = parseBinaryVdf(original);
  const exe = '"/home/deck/Applications/axrb-frame/com.test.game/launch.sh"';
  const appid = shortcutAppId(exe, 'Test Game');
  assert.equal(appid, (crc32(Buffer.from(`${exe}Test Game`)) | 0x80000000) >>> 0);
  assert.ok(appid >= 0x80000000);
  assert.equal(shortcutGameId(appid), ((BigInt(appid) << 32n) | 0x02000000n).toString());
  upsertShortcut(vdf, { appid, appName: 'Test Game', exe, startDir: '"/home/deck/Applications/axrb-frame/com.test.game"', icon: '/x/icon.png', tags: ['AXRB'] });
  let list = listShortcuts(vdf);
  assert.equal(list.length, 2);
  assert.deepEqual(list[1], { appid, appName: 'Test Game', exe, startDir: '"/home/deck/Applications/axrb-frame/com.test.game"', launchOptions: '', tags: ['AXRB'] });
  // The other entry's bytes are untouched: serialize it alone and compare.
  const bytes = serializeBinaryVdf(vdf);
  assert.ok(bytes.subarray(0, original.length - 2).equals(original.subarray(0, original.length - 2)));
  // An update keeps fields we do not manage.
  const reread = parseBinaryVdf(bytes);
  reread.nodes[0].value[1].value.find(n => n.key === 'LastPlayTime').value = 1700000000;
  upsertShortcut(reread, { appid, appName: 'Test Game', exe, startDir: '"/x"', tags: ['AXRB'] });
  assert.equal(reread.nodes[0].value[1].value.find(n => n.key === 'LastPlayTime').value, 1700000000);
  assert.deepEqual(listShortcuts(reread)[1].tags, ['AXRB']);
  assert.equal(removeShortcuts(reread, item => item.tags.includes('AXRB')), 1);
  assert.ok(serializeBinaryVdf(reread).equals(original));
});

test('text VDF reads library folders, app manifests and login users', () => {
  const data = parseTextVdf(`"libraryfolders"\n{\n\t"0"\n\t{\n\t\t"path"\t\t"/home/deck/.local/share/Steam"\n\t\t"apps" { "3029110" "123" }\n\t}\n\t// comment\n\t"1" { "path" "/run/media/sd \\"card\\"" }\n}\n`);
  assert.equal(data.libraryfolders['0'].path, '/home/deck/.local/share/Steam');
  assert.equal(data.libraryfolders['1'].path, '/run/media/sd "card"');
  assert.throws(() => parseTextVdf('"a" { "b" "c"'), /Unterminated/);
});

// --- fake device ------------------------------------------------------------------------

async function fakeDevice(t, { steamRunning = false, lepton = true, home: homeName = 'deck' } = {}) {
  const directory = await temp(t);
  const home = path.join(directory, homeName);
  const steam = path.join(home, '.local/share/Steam');
  await file(path.join(steam, 'steamapps/libraryfolders.vdf'), `"libraryfolders" { "0" { "path" "${steam.replaceAll('\\', '\\\\')}" } }`);
  if (lepton) {
    await file(path.join(steam, 'steamapps/appmanifest_3029110.acf'), '"AppState" { "appid" "3029110" "name" "Lepton" "installdir" "Lepton" }');
    await file(path.join(steam, 'steamapps/common/Lepton/lepton'), '#!/bin/sh\necho lepton "$@"\n', 0o755);
  }
  await file(path.join(steam, 'config/loginusers.vdf'), '"users" { "76561197960265829" { "AccountName" "old" "PersonaName" "Old" "MostRecent" "0" } "76561197960265828" { "AccountName" "deck" "PersonaName" "Deck" "MostRecent" "1" } }');
  await fs.mkdir(path.join(steam, 'userdata/100/config'), { recursive: true });
  const state = { running: steamRunning, started: Date.now() + 1000, opened: [], calls: [], containers: new Set() };
  const exec = async (command, args) => {
    state.calls.push([command, ...args]);
    if (command === 'podman' && args[0] === 'ps') return [...state.containers].join('\n');
    if (command === 'podman' && args[0] === 'kill') { state.containers.delete(args[1]); return ''; }
    if (command === 'steam' && args[0] === '-shutdown') { state.running = false; return ''; }
    return '';
  };
  const fakeSteam = new FrameSteam({ home, exec, processes: async () => state.running ? [{ name: 'steam', started: state.started }, { name: 'bash', started: 1 }] : [{ name: 'bash', started: 1 }],
    spawnDetached: (command, args) => { state.opened.push([command, ...args]); if (!args.length) state.running = true; } });
  const compat = path.join(directory, 'compat');
  await file(path.join(compat, 'libaxrb_frame_compat.so'), '\x7fELF');
  await file(path.join(compat, 'axrb_frame_compat.json'), '{}');
  const resources = frameResources({ root: directory, env: { AXRB_FRAME_COMPAT: compat, AXRB_FRAME_JAVA: process.execPath } });
  const settings = { downloadDir: path.join(directory, 'downloads') };
  const runtime = new FrameRuntime(directory, settings, () => {}, { steam: fakeSteam, resources, home, exec, pollInterval: 20 });
  return { directory, home, steam, state, runtime, settings, resources };
}

test('Steam on the device: root, Lepton by manifest name, accounts with the most recent first', async t => {
  const { runtime, steam } = await fakeDevice(t);
  const environment = await runtime.environment();
  assert.equal(environment.root, await fs.realpath(steam));
  assert.equal(environment.lepton.installed, true);
  assert.equal(environment.lepton.executable, path.join(await fs.realpath(steam), 'steamapps/common/Lepton/lepton'));
  assert.deepEqual(environment.accounts.map(a => [a.id, a.name, a.mostRecent]), [['100', 'Deck', true], ['101', 'Old', false]]);
  assert.equal(environment.running, false);
  const missing = await fakeDevice(t, { lepton: false });
  assert.equal((await missing.runtime.environment()).lepton.installed, false);
});

async function libraryGame(device, extra = {}) {
  const apk = await questApk(path.join(device.directory, 'downloads/game-axrb.apk'));
  const obb = await file(path.join(device.directory, 'downloads/main.42.com.test.game.obb'), 'obb data');
  return { id: 'meta:1', package: 'com.test.game', name: 'Test Game', apk, patched: true, framePatched: true, image: `data:image/png;base64,${PNG.toString('base64')}`,
    files: [{ kind: 'apk', path: apk, name: 'game-axrb.apk' }, { kind: 'obb', path: obb, name: 'main.42.com.test.game.obb' }], ...extra };
}

test('install stages the Lepton layout, launch.sh, artwork and an AXRB-tagged Steam shortcut', async t => {
  const device = await fakeDevice(t, { steamRunning: true });
  const game = await libraryGame(device);
  const stages = [];
  const result = await device.runtime.install(game, stage => stages.push(stage));
  const paths = installPaths(device.home, 'com.test.game');
  assert.equal(result.steamRunning, true);
  assert.equal(result.appid, shortcutAppId(`"${paths.launch}"`, 'Test Game'));
  assert.equal(result.gameid, shortcutGameId(result.appid));
  assert.equal(result.account, '100');
  assert.equal(await fs.readFile(paths.apk, 'utf8').then(() => true), true);
  assert.equal(await fs.readFile(path.join(paths.obb, 'main.42.com.test.game.obb'), 'utf8'), 'obb data');
  for (const directory of [paths.data, paths.shaders, paths.artwork]) assert.ok((await fs.stat(directory)).isDirectory());
  const script = await fs.readFile(paths.launch, 'utf8');
  assert.match(script, new RegExp(`SteamAppId=${result.appid}\\n`));
  assert.match(script, /STEAM_COMPAT_INSTALL_PATH='.*lepton-app'/);
  assert.match(script, /podman kill "\$container"/);
  assert.match(script, /trap 'stop_container; exit 143' TERM/);
  if (process.platform !== 'win32') assert.equal((await fs.stat(paths.launch)).mode & 0o111, 0o111);
  const root = await fs.realpath(device.steam);
  const vdf = parseBinaryVdf(await fs.readFile(path.join(root, 'userdata/100/config/shortcuts.vdf')));
  const [shortcut] = listShortcuts(vdf);
  assert.deepEqual(shortcut, { appid: result.appid, appName: 'Test Game', exe: `"${paths.launch}"`, startDir: `"${paths.directory}"`, launchOptions: '', tags: ['AXRB'] });
  const grid = path.join(root, 'userdata/100/config/grid');
  for (const name of [`${result.appid}.png`, `${result.appid}_hero.png`, `${result.appid}_icon.png`]) assert.ok(await fs.stat(path.join(grid, name)), name);
  assert.deepEqual(stages, ['Copying the game for Lepton', 'Adding the game to Steam']);
  // Reinstalling keeps one entry and backs up the previous file.
  await device.runtime.install(game);
  assert.equal(listShortcuts(parseBinaryVdf(await fs.readFile(path.join(root, 'userdata/100/config/shortcuts.vdf')))).length, 1);
  assert.ok(await fs.stat(path.join(root, 'userdata/100/config/shortcuts.vdf.axrb-backup')));
});

test('install refuses split APKs, unpatched APKs, missing Lepton and paths with spaces', async t => {
  const device = await fakeDevice(t);
  const game = await libraryGame(device);
  await assert.rejects(device.runtime.install({ ...game, files: [...game.files, { kind: 'split', path: game.apk, name: 'split.apk' }] }), /single APK/);
  await assert.rejects(device.runtime.install({ ...game, framePatched: false }), /Patch the game for the Steam Frame/);
  const noLepton = await fakeDevice(t, { lepton: false });
  await assert.rejects(noLepton.runtime.install(await libraryGame(noLepton)), /Install Lepton/);
  const spaced = await fakeDevice(t, { home: 'deck user' });
  await assert.rejects(spaced.runtime.install(await libraryGame(spaced)), /contains a space/);
  assert.throws(() => checkSpaceFree('/home/a$b', 'x'), /character/);
});

test('play through Steam opens rungameid and follows the Lepton container; Stop kills it', async t => {
  const device = await fakeDevice(t);
  const game = await libraryGame(device);
  const { appid } = await device.runtime.install(game);
  const ended = new Promise(resolve => device.runtime.launch(game, (code, detail) => resolve({ code, detail }), {}, { frame: { appid, viaSteam: true } }));
  assert.deepEqual(device.state.opened.at(-1), ['steam', `steam://rungameid/${shortcutGameId(appid)}`]);
  assert.ok(device.runtime.child);
  device.state.containers.add(containerName(appid));
  await new Promise(resolve => setTimeout(resolve, 100));
  await device.runtime.stop();
  assert.deepEqual(await ended, { code: 0, detail: '' });
  assert.ok(device.state.calls.some(call => call.join(' ') === `podman kill ${containerName(appid)}`));
  assert.equal(device.runtime.child, null);
});

test('play without Steam runs launch.sh, and a launch.sh that fails early is reported', async t => {
  const device = await fakeDevice(t);
  const game = await libraryGame(device);
  const { appid } = await device.runtime.install(game);
  const spawned = [];
  device.runtime.spawnProcess = (command, args, options) => {
    const child = new EventEmitter(); child.exitCode = null; child.kill = () => {};
    spawned.push({ command, options });
    setTimeout(() => { child.exitCode = 1; child.emit('exit', 1); }, 30);
    return child;
  };
  const result = await new Promise(resolve => device.runtime.launch(game, (code, detail) => resolve({ code, detail }), {}, { frame: { appid, viaSteam: false } }));
  assert.equal(spawned[0].command, installPaths(device.home, 'com.test.game').launch);
  assert.equal(result.code, 1);
  assert.match(result.detail, /launch\.sh exited with code 1.*launch\.log/);
  assert.throws(() => device.runtime.launch(game, () => {}, {}, {}), /Install the game/);
});

test('launch.sh sets Lepton\'s environment, logs, and kills the container on exit', async t => {
  if (process.platform === 'win32') { t.skip('needs a POSIX shell'); return; }
  const directory = await temp(t);
  const bin = path.join(directory, 'bin');
  const log = path.join(directory, 'calls.log');
  await file(path.join(bin, 'podman'), `#!/bin/sh\necho "podman $*" >> '${log}'\n`, 0o755);
  const lepton = await file(path.join(directory, 'lepton'), `#!/bin/sh\necho "lepton $* app=$STEAM_COMPAT_INSTALL_PATH id=$SteamAppId data=$STEAM_COMPAT_DATA_PATH lib=$STEAM_COMPAT_LIBRARY_PATHS dbus=$DBUS_SESSION_BUS_ADDRESS" >> '${log}'\n`, 0o755);
  const paths = installPaths(path.join(directory, 'home'), 'com.test.game');
  await fs.mkdir(paths.directory, { recursive: true });
  await file(paths.launch, launchScript({ title: 'Test', appid: 2999999999, lepton, paths }), 0o755);
  await exec(paths.launch, [], { env: { PATH: `${bin}:/usr/bin:/bin`, XDG_RUNTIME_DIR: '/run/user/1000' } });
  const calls = await fs.readFile(log, 'utf8');
  assert.match(calls, new RegExp(`lepton start app=${paths.app} id=2999999999 data=${paths.data} lib=${paths.directory} dbus=unix:path=/run/user/1000/bus`));
  assert.match(calls, /podman kill lepton-steamlaunch-2999999999/);
  assert.match(await fs.readFile(path.join(paths.directory, 'launch.log'), 'utf8'), /lepton exited with 0/);
});

test('uninstall removes the shortcut and artwork, and keeps saves only when asked', async t => {
  const device = await fakeDevice(t);
  const game = await libraryGame(device);
  const { appid } = await device.runtime.install(game);
  const paths = installPaths(device.home, 'com.test.game');
  await file(path.join(paths.data, 'save.dat'), 'progress');
  await device.runtime.uninstall(game, () => {}, { keepSaves: true });
  assert.deepEqual(await fs.readdir(paths.directory), ['lepton-data']);
  const root = await fs.realpath(device.steam);
  assert.equal(listShortcuts(parseBinaryVdf(await fs.readFile(path.join(root, 'userdata/100/config/shortcuts.vdf')))).length, 0);
  await assert.rejects(fs.access(path.join(root, 'userdata/100/config/grid', `${appid}.png`)));
  assert.ok(device.state.calls.some(call => call.join(' ') === `podman rm -f ${containerName(appid)}`));
  await device.runtime.install(game);
  assert.equal(await fs.readFile(path.join(paths.data, 'save.dat'), 'utf8'), 'progress');
  await device.runtime.uninstall(game, () => {}, { keepSaves: false });
  await assert.rejects(fs.access(paths.directory));
});

test('a shortcut dropped by Steam is restored while Steam is closed; restart waits for Steam to exit', async t => {
  const device = await fakeDevice(t);
  const game = await libraryGame(device);
  const { appid } = await device.runtime.install(game);
  const shortcuts = path.join(await fs.realpath(device.steam), 'userdata/100/config/shortcuts.vdf');
  await fs.writeFile(shortcuts, serializeBinaryVdf(emptyShortcuts()));
  device.state.running = true;
  assert.equal(await device.runtime.reconcile([{ ...game, installed: true }]), 0);
  device.state.running = false;
  assert.equal(await device.runtime.reconcile([{ ...game, installed: true }]), 1);
  assert.equal(listShortcuts(parseBinaryVdf(await fs.readFile(shortcuts)))[0].appid, appid);
  assert.equal(await device.runtime.reconcile([{ ...game, installed: true }]), 0);
  device.state.running = true;
  await device.runtime.steam.restart();
  assert.ok(device.state.calls.some(call => call.join(' ') === 'steam -shutdown'));
  assert.deepEqual(device.state.opened.at(-1), ['steam']);
});

test('the compatibility layer is required, and patches always include the launcher entry', async t => {
  const device = await fakeDevice(t);
  await fs.writeFile(device.resources.compatLibrary, 'AXRB-PLACEHOLDER: none');
  assert.deepEqual(await device.runtime.compatLayer(), { present: false, library: 'placeholder', manifest: 'ok' });
  await assert.rejects(device.runtime.injectCompatLayer('in.apk', 'out.apk'), /no Steam Frame OpenXR compatibility layer \(placeholder\)/);
  assert.deepEqual(withLauncherEntry([]), []);
  assert.deepEqual(withLauncherEntry(['--extra-patches=patch_x']), ['--extra-patches=patch_x']);
  assert.deepEqual(withLauncherEntry(['--patches=patch_a;patch_b=1,2']), ['--patches=patch_a;patch_b=1,2;patch_launcher_entry']);
  assert.deepEqual(withLauncherEntry(['--patches=patch_launcher_entry;patch_a']), ['--patches=patch_launcher_entry;patch_a']);
  const staged = path.join(device.directory, 'staged');
  const report = await stageCompatLayer(device.directory, staged, { env: { AXRB_FRAME_COMPAT: path.join(device.directory, 'nothing') } });
  assert.deepEqual(report.map(item => item.placeholder), [true, true]);
  assert.match(await fs.readFile(path.join(staged, 'libaxrb_frame_compat.so'), 'utf8'), /AXRB-PLACEHOLDER/);
  await assert.rejects(stageCompatLayer(device.directory, staged, { env: { AXRB_FRAME_COMPAT: path.join(device.directory, 'nothing'), AXRB_REQUIRE_FRAME_ARTIFACTS: '1' } }), /not found/);
});

test('Frame setup: missing Steam or Lepton, Install Lepton, then ready with an account', async t => {
  const device = await fakeDevice(t, { lepton: false });
  const saved = [];
  const options = { directory: path.join(device.directory, 'runtime'), runtime: device.runtime, select: async () => {}, save: async value => saved.push(value), changed: () => {}, java: process.execPath };
  const setup = new FrameSetup(options);
  const status = await setup.check();
  assert.equal(status.phase, 'lepton-missing');
  assert.equal(status.backend, 'frame');
  setup.installLepton();
  assert.deepEqual(device.state.opened.at(-1), ['steam', 'steam://install/3029110']);
  await assert.rejects(setup.start({ runtimeDirectory: options.directory, downloadDirectory: path.join(device.directory, 'games') }), /Install Lepton/);
  const ready = await fakeDevice(t);
  const readySetup = new FrameSetup({ ...options, runtime: ready.runtime });
  assert.equal((await readySetup.check()).phase, 'install');
  await assert.rejects(readySetup.start({ runtimeDirectory: options.directory, downloadDirectory: path.join(device.directory, 'games'), account: '999' }), /Steam accounts/);
  const done = await readySetup.start({ runtimeDirectory: options.directory, downloadDirectory: path.join(device.directory, 'games'), account: '101' });
  assert.equal(done.phase, 'ready');
  assert.equal(ready.runtime.settings.frameAccount, '101');
  assert.equal(done.frame.compat.present, true);
  assert.equal(done.frame.account, '101');
  const noSteam = new FrameSetup({ ...options, runtime: new FrameRuntime(device.directory, {}, () => {}, { steam: new FrameSteam({ home: path.join(device.directory, 'empty'), processes: async () => [] }), resources: device.resources, home: path.join(device.directory, 'empty') }) });
  assert.equal((await noSteam.check()).phase, 'steam-missing');
});

test('the Frame package is an ARM64 AppImage with the Emulatorless identity', async () => {
  const require = createRequire(import.meta.url);
  const config = require('../electron-builder.frame.cjs');
  const pkg = JSON.parse(await fs.readFile(new URL('../package.json', import.meta.url)));
  assert.equal(config.appId, 'org.axrb.emulatorless');
  assert.equal(config.productName, 'AXRB-Emulatorless');
  assert.deepEqual(config.linux.target, [{ target: 'AppImage', arch: ['arm64'] }]);
  assert.equal(config.linux.artifactName, 'AXRB-Emulatorless-${version}-SteamFrame-${arch}.${ext}');
  assert.equal(config.afterPack, './verify-frame-release.cjs');
  assert.deepEqual(config.extraResources, [{ from: '../out/distribution/frame/resources', to: '.' }]);
  assert.deepEqual(config.files, pkg.build.files);
  assert.equal(config.publish, null);
});
