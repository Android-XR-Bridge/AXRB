import { buildProfile, windowsUsesHle } from './core/build-profile.mjs';
import fs from 'node:fs/promises';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { createHash } from 'node:crypto';
import { extractZip } from './core/archive.mjs';
import { downloadFile } from './core/download.mjs';
import { verify } from './core/setup.mjs';
import { TEMURIN_21, javaRelease, sameJava } from './core/hle-deps.mjs';

const launcher = path.dirname(fileURLToPath(import.meta.url)), root = path.dirname(launcher);
const staging = path.join(root, 'out/distribution/resources'), runtime = path.join(staging, 'runtime');
await fs.rm(staging, { recursive: true, force: true });
await fs.mkdir(runtime, { recursive: true });
// The HLE runtime alone, or the files of the older backends (core/build-profile.mjs).
const usesHle = windowsUsesHle(buildProfile);
// The runtime runs only on the Java it was built with, which it brings along. A
// release has the pinned one: its license, notices and source archive are known.
const java = usesHle ? await javaRelease(path.join(root, 'out/hle/jdk')) : null;
if (usesHle && !sameJava(java, TEMURIN_21)) throw new Error(`out/hle was built with Java ${java.version || '(unknown)'} of ${java.vendor || '(unknown)'}, but releases have ${TEMURIN_21.version} of ${TEMURIN_21.vendor} (core/hle-deps.mjs). Build it with the JDK that launcher/release-java.mjs names.`);
// Match the OpenXR headers pinned in host/src/CMakeLists.txt. The checksum
// covers Khronos's complete NuGet artifact, not just the extracted desktop DLL.
const openxr = {
  url: 'https://github.com/KhronosGroup/OpenXR-SDK/releases/download/release-1.1.60/OpenXR.Loader.1.1.60.nupkg',
  size: 1767003, sha256: '93c800cfe3269a19683fe6fef51236c16a164c641a6903eff84c6b2816afe556',
};
const loaderArchive = path.join(root, 'out/distribution/OpenXR.Loader.1.1.60.nupkg');
if (!await verify(loaderArchive, openxr)) await downloadFile({ ...openxr, destination: loaderArchive, validate: value => {
  const url = new URL(value);
  if (url.protocol !== 'https:' || url.username || url.password || url.port ||
    !['github.com', 'release-assets.githubusercontent.com'].includes(url.hostname)) throw new Error('Unexpected Khronos download host');
} });
if (!await verify(loaderArchive, openxr)) throw new Error('OpenXR loader package checksum mismatch');
const loaderStaging = path.join(root, 'out/distribution/openxr-loader');
const loaderEntry = 'native/x64/release/bin/openxr_loader.dll';
await fs.rm(loaderStaging, { recursive: true, force: true });
await extractZip(loaderArchive, loaderStaging, { entries: [loaderEntry] });
// What the launcher itself needs to read APKs.
const readerFiles = ['launcher/inspect_apk.py', 'scripts/run/android_tools.py'].map(p => [p, p]);
const files = usesHle ? readerFiles : [
  ['out/distribution/build-host/bin/Release/axrb-host-bridge.exe', 'out/host/bin/Release/axrb-host-bridge.exe'],
  [`out/distribution/openxr-loader/${loaderEntry}`, 'out/host/bin/Release/openxr_loader.dll'],
  ['out/distribution/build-gpu/Release/axrb_gpu_layer.dll', 'out/gpu/Release/axrb_gpu_layer.dll'],
  ['out/distribution/build-clock/Release/axrb_clock_launcher.exe', 'out/clock/Release/axrb_clock_launcher.exe'],
  ['out/distribution/build-clock/Release/axrb_whpx_clock.dll', 'out/clock/Release/axrb_whpx_clock.dll'],
  ['out/distribution/build-clock/Release/MinHook-LICENSE.txt', 'licenses/MinHook.txt'],
  ...['out/android/audio/libaxrb_audio_compat.so', 'out/android/vulkan/libVkLayer_AXRB_runtime.so',
    'out/android/runtime-arm64-v8a/axrb-openxr-runtime-debug.apk', 'launcher/inspect_apk.py',
    'scripts/paths.ps1', 'scripts/emulator/windows_android_emulator.ps1', 'scripts/emulator/check_windows.ps1',
    'scripts/emulator/gpu_validation.ps1', 'scripts/emulator/windows_gpu.py',
    'scripts/emulator/android_runtime_policy.py', 'scripts/emulator/audio_policy.py', 'scripts/emulator/distribution.py',
    'scripts/emulator/storage_policy.py', 'scripts/emulator/unreal_memory_policy.py', 'scripts/emulator/qemu_multicore.py',
    'scripts/emulator/performance_policy.py', 'scripts/emulator/translator.py', 'scripts/emulator/p_core_affinity.ps1',
    'scripts/run/run_windows_game.ps1', 'scripts/run/run_direct_game.ps1', 'direct/tools/make_sysroot.py',
    'direct/tools/prepare_art_session.py',
    'scripts/run/fps_hud.ps1', 'scripts/run/stop_game.ps1',
    'scripts/run/performance_scan.ps1',
    'modules/performance_overlay/collect_guest_cpu.py', 'modules/performance_overlay/resource_history.py',
    'scripts/run/open_windows_features.ps1', 'scripts/run/android_app_label.py', 'scripts/run/steamvr_app_identity.py'].map(p => [p, p]),
];
// Include a locally built Digitalis bundle, with its notices and provenance.
// A source checkout without one still supports the existing Google translator.
async function addDigitalis(directory, relative = 'out/digitalis/prebuilts') {
  for (const item of await fs.readdir(directory, { withFileTypes: true })) {
    const next = `${relative}/${item.name}`;
    if (item.isDirectory()) await addDigitalis(path.join(directory, item.name), next);
    else files.push([next, next]);
  }
}
const digitalis = path.join(root, 'out/digitalis/prebuilts');
try { if (!usesHle && process.env.AXRB_SKIP_DIGITALIS !== '1') { await fs.access(digitalis); await addDigitalis(digitalis); } }
catch (error) { if (error.code !== 'ENOENT') throw error; }
// The older direct mode (scripts/build/build_direct.ps1 stages it in out/direct).
async function tree(directory) {
  const found = [];
  for (const item of await fs.readdir(path.join(root, directory), { withFileTypes: true })) {
    const relative = `${directory}/${item.name}`;
    if (item.isDirectory()) found.push(...await tree(relative)); else found.push([relative, relative]);
  }
  return found;
}
if (!usesHle) files.push(...await tree('out/direct'));
// The Maven standalone binary needs neither an installed SDK nor Java.
const aapt2 = {
  url: 'https://dl.google.com/dl/android/maven2/com/android/tools/build/aapt2/8.6.1-11315950/aapt2-8.6.1-11315950-windows.jar',
  size: 1947069, sha256: 'd7911de3afa8d5de1f1213f5244de7144093442d4fc20c8eb75d188ebe132ea5',
};
const aaptArchive = path.join(root, 'out/distribution/aapt2-windows.jar');
if (!await verify(aaptArchive, aapt2)) await downloadFile({ ...aapt2, destination: aaptArchive, validate: value => {
  if (value !== aapt2.url) throw new Error('Unexpected APK reader download URL');
} });
if (!await verify(aaptArchive, aapt2)) throw new Error('APK reader checksum mismatch');
await extractZip(aaptArchive, path.join(runtime, 'tools/aapt2'), { entries: ['aapt2.exe', 'NOTICE'] });
if (!usesHle) files.push(['scripts/run/android_tools.py', 'scripts/run/android_tools.py']);
const sha256 = {};
for (const name of ['aapt2.exe', 'NOTICE']) {
  sha256[`tools/aapt2/${name}`] = createHash('sha256').update(await fs.readFile(path.join(runtime, 'tools/aapt2', name))).digest('hex');
}
for (const [from, to] of files) {
  if (!buildProfile.emulatorEnabled && (to.startsWith('scripts/emulator/') || to.startsWith('out/clock/') ||
      ['scripts/run/run_windows_game.ps1', 'scripts/run/open_windows_features.ps1'].includes(to))) continue;
  const bytes = await fs.readFile(path.join(root, from));
  await fs.mkdir(path.dirname(path.join(runtime, to)), { recursive: true });
  await fs.writeFile(path.join(runtime, to), bytes);
  sha256[to] = createHash('sha256').update(bytes).digest('hex');
}
const digest = bytes => createHash('sha256').update(bytes).digest('hex');
if (usesHle) {
  // scripts/build/build_hle.ps1 stages it in out/hle. It uses the PC's OpenXR
  // runtime through the loader beside the program.
  const hle = path.join(staging, 'hle'), hashes = {};
  const parts = (await Promise.all(['bin', 'framework', 'guest', 'jdk'].map(name => tree(`out/hle/${name}`)))).flat().map(([from]) => [from, from.slice('out/hle/'.length)]);
  for (const [from, to] of [...parts, [`out/distribution/openxr-loader/${loaderEntry}`, 'bin/openxr_loader.dll']]) {
    const bytes = await fs.readFile(path.join(root, from));
    await fs.mkdir(path.dirname(path.join(hle, to)), { recursive: true });
    await fs.writeFile(path.join(hle, to), bytes);
    hashes[to] = digest(bytes);
  }
  await fs.writeFile(path.join(hle, 'distribution.json'), JSON.stringify({ version: 1, sha256: hashes }, null, 2));
}
const layer = { file_format_version: '1.2.0', layer: { name: 'VK_LAYER_AXRB_gpu_share', type: 'GLOBAL', library_path: '.\\axrb_gpu_layer.dll', api_version: '1.3.0', implementation_version: '1', description: 'AXRB Windows shared eye textures' } };
if (!usesHle) await fs.writeFile(path.join(runtime, 'out/gpu/Release/axrb_gpu_layer.json'), JSON.stringify(layer));
await fs.writeFile(path.join(runtime, 'distribution.json'), JSON.stringify({ version: 1, sha256 }, null, 2));
const python = { url: 'https://www.python.org/ftp/python/3.14.3/python-3.14.3-embed-amd64.zip', size: 12023245, sha256: 'ad4961a479dedbeb7c7d113253f8db1b1935586b73c27488712beec4f2c894e6' };
const archive = path.join(root, 'out/distribution/python.zip');
if (!await verify(archive, python)) await downloadFile({ ...python, destination: archive, validate: value => { if (new URL(value).origin !== 'https://www.python.org') throw new Error('Unexpected Python download host'); } });
if (!await verify(archive, python)) throw new Error('Python checksum mismatch');
await extractZip(archive, path.join(runtime, 'tools/python'));
await fs.appendFile(path.join(runtime, 'tools/python/python314._pth'), `\n${usesHle ? '' : '../../scripts/emulator\n'}../../scripts/run\n../../launcher\n`);
await fs.cp(path.join(launcher, 'licenses'), path.join(staging, 'licenses'), { recursive: true });
await fs.copyFile(path.join(runtime, 'tools/aapt2/NOTICE'), path.join(staging, 'licenses/aapt2-NOTICE.txt'));
await fs.cp(path.join(root, 'licenses'), path.join(staging, 'licenses'), { recursive: true });
await fs.copyFile(path.join(root, 'LICENSE'), path.join(staging, 'licenses/AXRB-LICENSE.txt'));
await fs.copyFile(path.join(root, 'CONTRIBUTING.md'), path.join(staging, 'licenses/CONTRIBUTING.md'));
for (const name of ['bc7e', 'bc7enc']) {
  await fs.copyFile(path.join(root, `runtime/vulkan/texture/${name}/LICENSE`), path.join(staging, `licenses/${name}.txt`));
}
await fs.copyFile(path.join(launcher, 'LICENSE'), path.join(staging, 'licenses/AXRB-launcher-GPL-3.0.txt'));
// axrb-direct.exe links Dynarmic, the libraries it vendors, Boost headers, mimalloc and zlib.
for (const [from, name] of [['dynarmic/LICENSE.txt', 'dynarmic.txt'], ['dynarmic/externals/fmt/LICENSE.rst', 'fmt.txt'],
  ['dynarmic/externals/mcl/LICENSE', 'mcl.txt'], ['dynarmic/externals/robin-map/LICENSE', 'robin-map.txt'],
  ['dynarmic/externals/xbyak/COPYRIGHT', 'xbyak.txt'], ['dynarmic/externals/zycore/LICENSE', 'zycore.txt'],
  ['dynarmic/externals/zydis/LICENSE', 'zydis.txt'], ['boost_1_84_0/LICENSE_1_0.txt', 'boost.txt'],
  ['mimalloc/LICENSE', 'mimalloc.txt'], ['zlib/LICENSE', 'zlib.txt']]) {
  await fs.copyFile(path.join(root, 'third_party', from), path.join(staging, 'licenses', name));
}
await fs.copyFile(path.join(launcher, 'THIRD_PARTY_NOTICES.md'), path.join(staging, 'licenses/THIRD_PARTY_NOTICES.md'));
// The DEX converter's libraries and the classes of OpenJDK in java-base-patch.jar.
if (usesHle) await fs.cp(path.join(root, 'out/hle/licenses'), path.join(staging, 'licenses'), { recursive: true });
else await fs.copyFile(path.join(root, 'out/direct/art/AOSP-NOTICE.xml.gz'), path.join(staging, 'licenses/AOSP-NOTICE.xml.gz'));
// Preserve the license texts for renderer dependencies, which Vite embeds in JS.
async function licenses(directory) {
  for (const item of await fs.readdir(directory, { withFileTypes: true })) {
    if (item.name.startsWith('.')) continue;
    const file = path.join(directory, item.name);
    if (item.isDirectory()) await licenses(file);
    else if (/^(license|copying|notice)(\.|$)/i.test(item.name)) {
      const target = path.join(staging, 'licenses/npm', path.relative(path.join(launcher, 'node_modules'), file));
      await fs.mkdir(path.dirname(target), { recursive: true }); await fs.copyFile(file, target);
    }
  }
}
await licenses(path.join(launcher, 'node_modules'));
console.log(`Prepared ${staging}`);
