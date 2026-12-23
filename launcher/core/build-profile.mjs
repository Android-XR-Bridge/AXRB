// Change emulatorEnabled to true before building to restore the legacy backend.
// This is deliberately independent of user settings and environment variables.
export const buildProfile = Object.freeze({
  productName: 'AXRB-Emulatorless',
  runtimeDirectory: 'AXRB-Emulatorless Runtime',
  emulatorEnabled: false,
  updatesEnabled: false,
  minimumMemoryGB: 6,
});
export function requireEmulator(enabled) {
  if (!enabled) throw new Error('The Android Emulator backend is disabled in this build.');
}
// The Linux build installs games into Waydroid, so install and uninstall stay
// available there and Play takes only the Waydroid backend. The emulator's own
// requests remain disabled on both platforms.
// The Steam Frame build installs games for Lepton the same way (backend 'frame'),
// and the macOS build installs them into HLE containers (backend 'hle').
export function checkBackendRequest(name, args, enabled, { waydroid = false, frame = false, hle = false } = {}) {
  if (enabled) return;
  if (waydroid || frame || hle) {
    const backend = frame ? 'frame' : hle ? 'hle' : 'waydroid';
    if (['startAndroid', 'stopAndroid', 'permissions', 'setPermission', 'storage', 'setupResume', 'chooseSetupArchives', 'questDevices', 'questGames', 'questImport', 'debloat'].includes(name) ||
        (name === 'play' && args[1] && args[1] !== backend)) throw new Error(name === 'play' || name.startsWith('quest') || name === 'debloat' ? `This feature is not available in the ${hle ? 'macOS' : 'Linux'} build.` : 'The Android Emulator backend is disabled in this build.');
    return;
  }
  if (['install', 'uninstall', 'startAndroid', 'stopAndroid', 'permissions', 'setPermission', 'storage', 'setupResume', 'chooseSetupArchives'].includes(name) ||
      (name === 'play' && args[1] && args[1] !== 'direct')) requireEmulator(false);
}
