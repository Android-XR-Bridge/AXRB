// What a Windows release that plays through the HLE runtime contains. Names are
// relative to the packaged app's resources folder, with forward slashes.
// The list is complete: a file of the older backends, or one left over in the
// staging folder, makes the build fail instead of reaching players.
const hleFiles = [
  ...['axrb-container.exe', 'axrb-direct.exe', 'openxr_loader.dll'].map(name => `hle/bin/${name}`),
  // framework/lib has the DEX converter's libraries, whose names carry versions.
  ...['framework.jar', 'framework-res.apk', 'java-base-patch.jar', 'axrb-converter.jar'].map(name => `hle/framework/${name}`),
  ...['libaxrb_libc.so', 'libaxrb_extra.so', 'libaxrb_nativeactivity.so', 'libaaudio.so', 'libOpenSLES.so'].map(name => `hle/guest/lib64/${name}`),
  // The Java the runtime was built with, which build_hle.ps1 makes with jlink.
  ...['bin/java.exe', 'bin/server/jvm.dll', 'lib/modules', 'release', 'legal/java.base/LICENSE'].map(name => `hle/jdk/${name}`),
];
const converterLibraries = ['asm-tree', 'd2j-external', 'dex-ir', 'dex-reader', 'dex-reader-api', 'dex-tools', 'dex-translator'];
// What the launcher itself needs to read APKs.
const launcherFiles = ['launcher/inspect_apk.py', 'scripts/run/android_tools.py', 'tools/aapt2/aapt2.exe', 'tools/aapt2/NOTICE'].map(name => `runtime/${name}`);
const manifests = ['runtime/distribution.json', 'hle/distribution.json'];
const licenses = ['AXRB-LICENSE.txt', 'AXRB-launcher-GPL-3.0.txt', 'THIRD_PARTY_NOTICES.md', 'Apache-2.0.txt', 'JsonCpp.txt', 'NDK-NOTICE.txt',
  'aapt2-NOTICE.txt', 'boost.txt', 'dynarmic.txt', 'fmt.txt', 'mcl.txt', 'robin-map.txt', 'xbyak.txt', 'zycore.txt', 'zydis.txt', 'mimalloc.txt', 'zlib.txt',
  'dex2jar.txt', 'dex2jar-NOTICE.txt', 'dex2jar-libraries.txt',
  // Beside it the sources of whatever java-base-patch.jar replaces (scripts/build/openjdk_sources.py).
  ...['README.txt', 'LICENSE', 'java.base/java/io/FileInputStream.java'].map(name => `openjdk/${name}`)].map(name => `licenses/${name}`);

const listed = new Set([...hleFiles, ...launcherFiles, ...manifests]);
const allowed = name => listed.has(name) || /^hle\/framework\/lib\/[^/]+\.jar$/.test(name) || /^runtime\/tools\/python\//.test(name) ||
  // Of the JDK neither its tools nor its sources.
  (/^hle\/jdk\/(bin|conf|legal|lib)\//.test(name) && !/\/(jlink|javac)\.exe$|\/src\.zip$/.test(name)) ||
  (name.startsWith('licenses/') && !/AOSP-NOTICE|MinHook/.test(name)) || /^(app\.asar$|app\.asar\.unpacked\/|elevate\.exe$|app-update\.yml$)/.test(name);

// The reasons why these files are not a complete release, [] if they are one.
function releaseProblems(names) {
  const present = new Set(names);
  const library = name => names.some(file => file.startsWith(`hle/framework/lib/${name}-`) && /^\d/.test(file.slice(`hle/framework/lib/${name}-`.length)));
  return [
    ...[...hleFiles, ...launcherFiles, 'runtime/tools/python/python.exe', ...manifests, ...licenses].filter(name => !present.has(name)).map(name => `missing: ${name}`),
    ...converterLibraries.filter(name => !library(name)).map(name => `missing: hle/framework/lib/${name}-<version>.jar`),
    ...names.filter(name => !allowed(name)).map(name => `does not belong in a release: ${name}`),
  ];
}
module.exports = { hleFiles, launcherFiles, converterLibraries, releaseProblems };
