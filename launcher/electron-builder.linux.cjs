// electron-builder configuration of the Linux build: AppImage and deb, x64.
// Same identity and app files as the Windows build (package.json "build"),
// with the resources staged by prepare-linux-release.mjs. Build it with
// scripts/build/build_linux_launcher.sh.
const base = require('./package.json').build;

const { win, portable, nsis, ...shared } = base;
module.exports = {
  ...shared,
  directories: { output: process.env.AXRB_LINUX_OUTPUT || '../out/releases/linux' },
  extraResources: [{ from: '../out/distribution/linux/resources', to: '.' }],
  // The Windows hooks verify NSIS extraction and the Windows APK reader.
  beforePack: null,
  afterPack: './verify-linux-release.cjs',
  // deb metadata requires a homepage; package.json stays as the Windows build has it.
  extraMetadata: { homepage: 'https://github.com/TheReal-Flo/AXRB-BS' },
  linux: {
    target: [{ target: 'AppImage', arch: ['x64'] }, { target: 'deb', arch: ['x64'] }],
    executableName: 'axrb-emulatorless',
    artifactName: 'AXRB-Emulatorless-${version}-${arch}.${ext}',
    icon: '../out/distribution/linux/icons',
    category: 'Game',
    synopsis: 'Quest game library and launcher for Waydroid',
    description: 'Runs Quest games in Waydroid with the Digitalis ARM64 bridge and the AXRB OpenXR runtime, presenting them on any Linux OpenXR runtime.',
    maintainer: 'AXRB contributors <https://github.com/TheReal-Flo/AXRB-BS>',
    vendor: 'AXRB contributors',
    desktop: { entry: { StartupWMClass: base.productName, Keywords: 'VR;OpenXR;Quest;Android;Waydroid;' } },
  },
  deb: {
    // electron-builder's defaults plus python3, which runs axrb-waydroid and
    // the APK reader, and the OpenXR loader, which axrb-host loads. Waydroid
    // itself comes from the distribution or repo.waydro.id; first-run setup
    // explains how to install it.
    depends: ['libgtk-3-0', 'libnotify4', 'libnss3', 'libxss1', 'libxtst6', 'xdg-utils', 'libatspi2.0-0', 'libuuid1', 'libsecret-1-0', 'python3',
      'libopenxr-loader1'],
    recommends: ['waydroid', 'adb', 'pkexec'],
    artifactName: 'AXRB-Emulatorless-${version}-${arch}.${ext}',
  },
  appImage: { artifactName: 'AXRB-Emulatorless-${version}-${arch}.${ext}' },
};
