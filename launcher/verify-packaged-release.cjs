// Verify the copied application payload too, before it goes into the installer.
const verify = require('./verify-release.cjs');
const path = require('node:path');
const { promisify } = require('node:util');
const execFile = promisify(require('node:child_process').execFile);
module.exports = async context => {
  await verify(null, context.appOutDir);
  const { buildProfile, windowsUsesHle } = await import('./core/build-profile.mjs');
  const usesHle = windowsUsesHle(buildProfile);
  if (!buildProfile.emulatorEnabled) {
    const fs = require('node:fs/promises');
    for (const name of ['scripts/emulator/windows_android_emulator.ps1', 'scripts/run/run_windows_game.ps1', 'out/clock/Release/axrb_clock_launcher.exe']) {
      const present = await fs.access(path.join(context.appOutDir, 'resources/runtime', name)).then(() => true, () => false);
      if (present) throw new Error('Emulator component leaked into Emulatorless package: ' + name);
    }
    if (context.packager.config.appId !== 'org.axrb.emulatorless') throw new Error('Emulatorless package must use its own install identity.');
    console.log('Independent Emulatorless identity and excluded emulator payload verified.');
  }
  await verifyUpdates(context, buildProfile);
  await require('./verify-nsis-extraction.cjs')(context);
  const root = path.join(context.appOutDir, 'resources/runtime');
  // Exercise the shipped reader with only Windows on PATH, no SDK or Java.
  const env = Object.fromEntries(Object.entries(process.env).filter(([key]) => !/^(path|android_home|android_sdk_root|java_home|pythonpath|pythonhome)$/i.test(key)));
  env.PATH = `${process.env.SystemRoot}\\System32;${process.env.SystemRoot}`;
  const [sample, name] = usesHle ? [path.join(context.appOutDir, 'resources/hle/framework/framework-res.apk'), 'android']
    : [path.join(root, 'out/android/runtime-arm64-v8a/axrb-openxr-runtime-debug.apk'), 'com.axrb.openxrruntime'];
  const { stdout } = await execFile(path.join(root, 'tools/aapt2/aapt2.exe'), ['dump', 'badging', sample], { env, windowsHide: true });
  if (!new RegExp(`^package: name='${name}'`, 'm').test(stdout)) throw new Error('Bundled APK reader failed its SDK-free smoke test.');
  await execFile(path.join(root, 'tools/python/python.exe'), ['-c',
    'from android_tools import find_aapt2; import subprocess; subprocess.run([str(find_aapt2()), "version"], check=True)'], { env, windowsHide: true });
  if (usesHle) await verifyHle(path.join(context.appOutDir, 'resources/hle/bin'), env);
  else await execFile(path.join(root, 'tools/python/python.exe'),
    [path.join(root, 'direct/tools/prepare_art_session.py'), '--help'], { env, windowsHide: true });
  console.log('Bundled APK reader verified without SDK, Java or system Python on PATH.');
};
// Only the setup's launcher updates itself, from this project's releases
// (core/updates.mjs). electron-builder writes the address before this hook runs.
async function verifyUpdates({ appOutDir, packager, targets }, { updatesEnabled }) {
  const feed = await require('node:fs/promises').readFile(path.join(appOutDir, 'resources/app-update.yml'), 'utf8').catch(() => '');
  if (packager.config.publish) throw new Error('Only build.win may name an update channel: the other systems take the rest of the settings over.');
  const expected = updatesEnabled && targets.some(target => target.name === 'nsis');
  if (Boolean(feed) !== expected) throw new Error(expected ? 'The setup would install a launcher without updates.' : 'Only the setup may contain an update channel.');
  if (feed && !['provider: github', 'owner: Android-XR-Bridge', 'repo: AXRB'].every(line => feed.split(/\r?\n/).includes(line))) throw new Error(`Unexpected update channel:\n${feed}`);
}
// Both programs start with nothing but Windows on PATH: no Visual C++ runtime,
// no Java, and the framework and guest libraries found from where they are. So does
// Java with its changed classes, which it refuses at once if they are of another update.
async function verifyHle(bin, env) {
  const fs = require('node:fs/promises'), os = require('node:os');
  const containers = await fs.mkdtemp(path.join(os.tmpdir(), 'axrb-package-'));
  try {
    const { stdout } = await execFile(path.join(bin, 'axrb-container.exe'), ['--root', containers, 'list', '--json'], { env, windowsHide: true });
    if (JSON.parse(stdout).length !== 0) throw new Error('axrb-container listed apps in an empty folder.');
    // Without arguments the runner prints its usage and ends with 2.
    const usage = await execFile(path.join(bin, 'axrb-direct.exe'), [], { env, windowsHide: true }).then(() => null, error => error);
    if (usage?.code !== 2) throw new Error(`axrb-direct did not start: ${usage?.message || 'unexpected exit code 0'}`);
    await execFile(path.join(bin, '../jdk/bin/java.exe'), [`--patch-module=java.base=${path.join(bin, '../framework/java-base-patch.jar')}`, '-version'], { env, windowsHide: true });
  } finally { await fs.rm(containers, { recursive: true, force: true }); }
  console.log('HLE runtime starts from the packaged app.');
}
