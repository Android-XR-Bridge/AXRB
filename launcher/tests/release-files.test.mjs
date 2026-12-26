// The files of a Windows release (core/hle-release-files.cjs): the HLE runtime
// complete, and nothing of the ART-based direct mode or the emulator.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs/promises';
import os from 'node:os';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import release from '../core/hle-release-files.cjs';
import directRuntimeFiles from '../core/direct-runtime-files.cjs';
import { buildProfile, windowsUsesHle } from '../core/build-profile.mjs';
import { findRuntimeFiles, hleResources } from '../core/hle.mjs';

const launcher = path.dirname(path.dirname(fileURLToPath(import.meta.url)));
const { hleFiles, launcherFiles, converterLibraries, releaseProblems } = release;
const complete = [...hleFiles, ...launcherFiles, 'runtime/tools/python/python.exe', 'runtime/tools/python/python314.zip', 'runtime/distribution.json', 'hle/distribution.json',
  ...converterLibraries.map(name => `hle/framework/lib/${name}-2.4.38.jar`), 'hle/framework/lib/antlr-runtime-3.5.3.jar',
  ...['AXRB-LICENSE.txt', 'AXRB-launcher-GPL-3.0.txt', 'THIRD_PARTY_NOTICES.md', 'Apache-2.0.txt', 'JsonCpp.txt', 'NDK-NOTICE.txt', 'aapt2-NOTICE.txt', 'boost.txt', 'dynarmic.txt',
    'fmt.txt', 'mcl.txt', 'robin-map.txt', 'xbyak.txt', 'zycore.txt', 'zydis.txt', 'mimalloc.txt', 'zlib.txt', 'dex2jar.txt', 'dex2jar-NOTICE.txt', 'dex2jar-libraries.txt',
    'openjdk/README.txt', 'openjdk/LICENSE', 'openjdk/FileInputStream.java', 'openjdk/FileOutputStream.java', 'openjdk/RandomAccessFile.java', 'npm/react/LICENSE'].map(name => `licenses/${name}`),
  'app.asar'];

test('releases play through the HLE runtime', () => {
  assert.deepEqual([buildProfile.emulatorEnabled, buildProfile.artDirectEnabled], [false, false]);
  assert.equal(windowsUsesHle(), true);
});

test('a complete release has no problems, and each missing file is named', () => {
  assert.deepEqual(releaseProblems(complete), []);
  for (const name of [...hleFiles, ...launcherFiles]) assert.deepEqual(releaseProblems(complete.filter(file => file !== name)), [`missing: ${name}`]);
  assert.deepEqual(releaseProblems(complete.filter(file => !file.includes('/dex-translator-'))), ['missing: hle/framework/lib/dex-translator-<version>.jar']);
  // dex-reader-api is another library than dex-reader.
  assert.deepEqual(releaseProblems(complete.filter(file => file !== 'hle/framework/lib/dex-reader-2.4.38.jar')), ['missing: hle/framework/lib/dex-reader-<version>.jar']);
});

test('files of the ART-based mode and of the emulator do not belong in a release', () => {
  const old = [...directRuntimeFiles.map(name => `runtime/${name}`), 'licenses/AOSP-NOTICE.xml.gz',
    ...['out/android/runtime-arm64-v8a/axrb-openxr-runtime-debug.apk', 'out/host/bin/Release/axrb-host-bridge.exe', 'out/gpu/Release/axrb_gpu_layer.dll', 'out/clock/Release/axrb_whpx_clock.dll',
      'scripts/run/run_windows_game.ps1', 'scripts/emulator/windows_android_emulator.ps1'].map(name => `runtime/${name}`),
    // Of guest/lib64 only AXRB's own three libraries: the rest stands in for Android's in the ART mode.
    ...['libandroid.so', 'libvulkan.so', 'libEGL.so', 'libGLESv2.so', 'libaaudio.so', 'libOpenSLES.so', 'libopenxr_runtime.so'].map(name => `hle/guest/lib64/${name}`),
    'hle/bin/axrb-direct.pdb', 'hle/framework/framework-work/sources.txt'];
  for (const name of old) assert.deepEqual(releaseProblems([...complete, name]), [`does not belong in a release: ${name}`]);
});

test('the release has the files where the launcher looks for them', async t => {
  const dir = await fs.mkdtemp(path.join(os.tmpdir(), 'axrb-release-'));
  t.after(() => fs.rm(dir, { recursive: true, force: true, maxRetries: 5 }));
  for (const name of hleFiles) { const file = path.join(dir, name); await fs.mkdir(path.dirname(file), { recursive: true }); await fs.writeFile(file, 'x'); }
  const resources = hleResources({ host: 'windows', packaged: true, resourcesPath: dir, env: {} });
  for (const file of [resources.container, resources.runtime, path.join(resources.bin, 'openxr_loader.dll')]) await fs.access(file);
  const found = await findRuntimeFiles(resources.bin);
  assert.ok(found.framework && found.guest);
});

test('the release scripts build the same flavour', async () => {
  const root = path.dirname(launcher), read = name => fs.readFile(path.join(root, name), 'utf8');
  const [installer, hle, prepare] = await Promise.all(['scripts/build/installer.ps1', 'scripts/build/build_hle.ps1', 'launcher/prepare-release.mjs'].map(read));
  assert.match(installer, /windowsUsesHle/);
  assert.match(prepare, /windowsUsesHle\(buildProfile\)/);
  // A release must not need Android's system image.
  assert.doesNotMatch(hle, /sys-img|make_sysroot|build_art_/);
  for (const name of hleFiles.filter(name => !name.endsWith('openxr_loader.dll'))) assert.ok(hle.includes(`'${path.posix.basename(name)}'`), name);
});
