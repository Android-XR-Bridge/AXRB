// electron-builder configuration of the macOS launcher: an .app directory that
// scripts/package/macos_dmg.sh wraps in a drag-and-drop DMG. Same identity as
// the Windows build (package.json "build"), with the HLE runtime staged by
// the packaging script. Ad-hoc signing is applied after pack (no Developer ID).
const base = require('./package.json').build;

const { win, portable, nsis, ...shared } = base;
module.exports = {
  ...shared,
  directories: { output: process.env.AXRB_MACOS_OUTPUT || '../out/releases/macos' },
  extraResources: [{ from: '../out/distribution/macos/resources', to: '.' }],
  files: [
    ...base.files,
    'assets/axrb.icns',
  ],
  beforePack: null,
  afterPack: null,
  mac: {
    target: [{ target: 'dir', arch: [process.env.AXRB_MACOS_ARCH || 'arm64'] }],
    category: 'public.app-category.games',
    icon: 'assets/axrb.icns',
    identity: null,
    hardenedRuntime: false,
    gatekeeperAssess: false,
    artifactName: 'AXRB-Emulatorless-${version}-mac-${arch}.${ext}',
    extendInfo: {
      CFBundleDisplayName: 'AXRB',
      CFBundleName: 'AXRB-Emulatorless',
      LSMinimumSystemVersion: '13.3',
      NSHighResolutionCapable: true,
      NSMicrophoneUsageDescription: 'AXRB uses the microphone when a game asks for it.',
    },
  },
};
