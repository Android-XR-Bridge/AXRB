// What a Windows build plays games with. With both flags off: the HLE runtime
// (core/hle.mjs, docs/hle_runtime.md). Each flag restores an older way:
//   artDirectEnabled   the ART-based direct mode (docs/direct_mode.md)
//   emulatorEnabled    the Android Emulator, with that direct mode beside it
// This is deliberately independent of user settings and environment variables.
// The flags also choose what the packaged launcher carries (prepare-release.mjs,
// scripts/build/installer.ps1): a release has the files of one way only.
// updatesEnabled: the launcher that the Windows setup installs offers new releases
// (core/updates.mjs). No other build does, whatever this says.
export const buildProfile = Object.freeze({
  productName: 'AXRB-Emulatorless',
  runtimeDirectory: 'AXRB-Emulatorless Runtime',
  emulatorEnabled: false,
  artDirectEnabled: false,
  updatesEnabled: true,
  minimumMemoryGB: 6,
});
export const windowsUsesHle = (profile = buildProfile) => !profile.emulatorEnabled && !profile.artDirectEnabled;
export function requireEmulator(enabled) {
  if (!enabled) throw new Error('The Android Emulator backend is disabled in this build.');
}
// The Linux build installs games into Waydroid, so install and uninstall stay
// available there and Play takes only the Waydroid backend. The emulator's own
// requests remain disabled on both platforms.
// The Steam Frame build installs games for Lepton the same way (backend 'frame'),
// and the macOS and Windows builds install them into HLE containers (backend
// 'hle'). Windows keeps the import from a Quest over adb.
export function checkBackendRequest(name, args, enabled, { waydroid = false, frame = false, hle = false, windows = false } = {}) {
  if (enabled) return;
  if (hle && windows) {
    if (name === 'play' && args[1] && args[1] !== 'hle') throw new Error(args[1] === 'direct' ? 'The older direct mode is not part of this build. Games run in AXRB\u2019s HLE runtime.' : `The "${args[1]}" backend is disabled in this build.`);
    if (['startAndroid', 'stopAndroid', 'permissions', 'setPermission', 'storage', 'setupResume', 'chooseSetupArchives', 'debloat'].includes(name)) requireEmulator(false);
    return;
  }
  if (waydroid || frame || hle) {
    const backend = frame ? 'frame' : hle ? 'hle' : 'waydroid';
    if (['startAndroid', 'stopAndroid', 'permissions', 'setPermission', 'storage', 'setupResume', 'chooseSetupArchives', 'questDevices', 'questGames', 'questImport', 'debloat'].includes(name) ||
        (name === 'play' && args[1] && args[1] !== backend)) throw new Error(name === 'play' || name.startsWith('quest') || name === 'debloat' ? `This feature is not available in the ${hle ? 'macOS' : 'Linux'} build.` : 'The Android Emulator backend is disabled in this build.');
    return;
  }
  if (['install', 'uninstall', 'startAndroid', 'stopAndroid', 'permissions', 'setPermission', 'storage', 'setupResume', 'chooseSetupArchives'].includes(name) ||
      (name === 'play' && args[1] && args[1] !== 'direct')) requireEmulator(false);
}
