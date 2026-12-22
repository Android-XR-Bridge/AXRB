// electron-builder configuration of the Steam Frame build: an ARM64 Linux
// AppImage for the Frame's desktop mode (docs/steam_frame.md). Same identity
// and app files as the Windows build, with the resources staged by
// prepare-frame-release.mjs. Build it with scripts/build/build_frame_launcher.sh.
const base = require('./package.json').build;

const { win, portable, nsis, ...shared } = base;
module.exports = {
  ...shared,
  directories: { output: process.env.AXRB_FRAME_OUTPUT || '../out/releases/frame' },
  extraResources: [{ from: '../out/distribution/frame/resources', to: '.' }],
  beforePack: null,
  afterPack: './verify-frame-release.cjs',
  extraMetadata: { homepage: 'https://github.com/TheReal-Flo/AXRB-BS' },
  linux: {
    target: [{ target: 'AppImage', arch: ['arm64'] }],
    executableName: 'axrb-emulatorless',
    artifactName: 'AXRB-Emulatorless-${version}-SteamFrame-${arch}.${ext}',
    icon: '../out/distribution/frame/icons',
    category: 'Game',
    synopsis: 'Quest game library and launcher for the Steam Frame',
    description: 'Patches Quest games with OVRPort, adds an OpenXR compatibility layer, installs them for Lepton and adds them to the Steam library on the Steam Frame.',
    desktop: { entry: { StartupWMClass: base.productName, Keywords: 'VR;OpenXR;Quest;Android;Lepton;Steam Frame;' } },
  },
  appImage: { artifactName: 'AXRB-Emulatorless-${version}-SteamFrame-${arch}.${ext}' },
};
