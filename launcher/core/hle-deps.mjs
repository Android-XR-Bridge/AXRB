// First-launch downloads for the HLE runtime on macOS and Windows. MoltenVK is
// Apache-2.0 and is bundled with the macOS app; Windows has Vulkan from the
// graphics driver. The JDK is Eclipse Temurin 21 (GPLv2 with Classpath
// Exception); the Windows package brings its Java along instead, made from the JDK
// pinned here (scripts/build/build_hle.ps1). ANGLE comes from Google's Android Emulator package: the user
// downloads it from Google after accepting the Android SDK license, and AXRB
// keeps only libEGL and libGLESv2. Receipts live in the runtime folder so a
// later launch does not download again.
import { spawn } from 'node:child_process';
import { createHash } from 'node:crypto';
import { createWriteStream } from 'node:fs';
import fs from 'node:fs/promises';
import os from 'node:os';
import path from 'node:path';
import { pipeline } from 'node:stream/promises';
import { extractZip } from './archive.mjs';

// The two hosts of the HLE runtime differ in file names. Everything that is not
// Windows uses the macOS names, as the tests on Linux do. On Windows ANGLE needs the
// Vulkan loader of its package beside it: without that it falls back to Direct3D 11,
// where the runtime's apps stay black.
export const hleHost = (platform = process.platform) => platform === 'win32' ? 'windows' : 'macos';
export const HOST_FILES = {
  macos: { container: 'axrb-container', runtime: 'axrb-hle', jvm: ['lib', 'server', 'libjvm.dylib'], java: ['bin', 'java'], angle: ['libEGL.dylib', 'libGLESv2.dylib'] },
  windows: { container: 'axrb-container.exe', runtime: 'axrb-direct.exe', jvm: ['bin', 'server', 'jvm.dll'], java: ['bin', 'java.exe'], angle: ['libEGL.dll', 'libGLESv2.dll', 'vulkan-1.dll'] },
};

export const TEMURIN_21 = {
  version: '21.0.13.1+2',
  vendor: 'Eclipse Adoptium',
  license: 'https://adoptium.net/about/',
  packages: {
    arm64: {
      url: 'https://github.com/adoptium/temurin21-binaries/releases/download/jdk-21.0.13.1%2B2/OpenJDK21U-jdk_aarch64_mac_hotspot_21.0.13.1_2.tar.gz',
      size: 199772678,
      sha256: '48067f2b7c958ed104a9d8a5749be7d25220b0a356b4d2d1bcfaab3e16ad0b14',
    },
    x64: {
      url: 'https://github.com/adoptium/temurin21-binaries/releases/download/jdk-21.0.13.1%2B2/OpenJDK21U-jdk_x64_mac_hotspot_21.0.13.1_2.tar.gz',
      size: 193986883,
      sha256: '1b5eff1741bb83d32e2e19aade71452bb42e40f047c01d3e178d438304c9a26d',
    },
  },
  windows: {
    x64: {
      url: 'https://github.com/adoptium/temurin21-binaries/releases/download/jdk-21.0.13.1%2B2/OpenJDK21U-jdk_x64_windows_hotspot_21.0.13.1_2.zip',
      size: 205447663,
      sha256: 'bbebea1469996b276683c9299c227b294f85c847039c82633218186a4ad4fbf2',
    },
  },
  // Published beside a setup that contains this Java (GPLv2, section 3).
  sources: {
    url: 'https://github.com/adoptium/temurin21-binaries/releases/download/jdk-21.0.13.1%2B2/OpenJDK21U-jdk-sources_21.0.13.1_2.tar.gz',
    size: 115300994,
    sha256: '427e3eaec042f61c93258b5a42c86f3ddbad45a2ba95132dd4a3e3c07414bc8c',
  },
};

// Pinned emulator packages that carry ANGLE (on Metal for macOS, on Vulkan for
// Windows). Only its two libraries are kept. Update the pin together with a new
// SHA-256. The Windows package is the one core/components.json pins for the
// Android Emulator build; its ANGLE is what the runtime is tested with.
export const EMULATOR_ANGLE = {
  license: 'https://developer.android.com/studio/terms',
  packages: {
    arm64: {
      url: 'https://dl.google.com/android/repository/emulator-darwin_aarch64-17302827.zip',
      size: 417485595,
      sha256: 'c02a91fb189c62ed92f137fbf2e3c8b048b326f3e91f2374a26e12325f0225ba',
    },
    x64: {
      url: 'https://dl.google.com/android/repository/emulator-darwin_x64-17302827.zip',
      size: 491159281,
      sha256: 'fb83e2bb836ddce17261d80470c578d7629e7fb2f5f41eb7291101827021ab0c',
    },
  },
  windows: {
    x64: {
      url: 'https://dl.google.com/android/repository/emulator-windows_x64-15261927.zip',
      size: 418625872,
      sha256: 'e768552aed01356784c71ad26b6493340101cea56f38d17396efea638248f024',
    },
  },
};

const pinnedPackage = (pins, host, arch) => (host === 'windows' ? pins.windows : pins.packages)[arch];

export function hostArch(arch = process.arch) {
  return arch === 'x64' ? 'x64' : 'arm64';
}

export function depsDirectory(runtimeDirectory) {
  return path.join(runtimeDirectory, 'hle-deps');
}

export function receiptPath(runtimeDirectory) {
  return path.join(depsDirectory(runtimeDirectory), 'receipt.json');
}

export async function readReceipt(runtimeDirectory) {
  try { return JSON.parse(await fs.readFile(receiptPath(runtimeDirectory), 'utf8')); }
  catch { return {}; }
}

export async function writeReceipt(runtimeDirectory, receipt) {
  const directory = depsDirectory(runtimeDirectory);
  await fs.mkdir(directory, { recursive: true });
  const file = receiptPath(runtimeDirectory);
  await fs.writeFile(file + '.tmp', JSON.stringify(receipt, null, 2) + '\n');
  await fs.rename(file + '.tmp', file);
}

const isFile = async file => { try { return (await fs.stat(file)).isFile(); } catch { return false; } };

// Which Java a folder holds, as its `release` file says: '21.0.13.1+2' of
// 'Eclipse Adoptium' for the pinned one.
export async function javaRelease(home) {
  const release = await fs.readFile(path.join(home, 'release'), 'utf8').catch(() => '');
  const value = name => new RegExp(`^${name}="([^"]*)"`, 'm').exec(release)?.[1] ?? '';
  return { version: value('JAVA_RUNTIME_VERSION').replace(/-LTS.*$/, ''), vendor: value('IMPLEMENTOR'),
    feature: value('JAVA_VERSION').split('.')[0], x64: ['x86_64', 'amd64'].includes(value('OS_ARCH')) };
}
export const sameJava = (one, other) => Boolean(one?.version) && one.version === other?.version && one.vendor === other?.vendor;

// The home of a Java 21, '' if there is none in the folder. The Windows launcher
// hands it to axrb-container, which does not ask its version, and JAVA_HOME often
// names another one there (Java 8 or 17 of another program).
export async function jdkHome(directory, host = hleHost()) {
  if (!directory) return '';
  const { jvm, java } = HOST_FILES[host];
  for (const home of host === 'windows' ? [directory] : [directory, path.join(directory, 'Contents', 'Home')]) {
    if (!await isFile(path.join(home, ...jvm)) || !await isFile(path.join(home, ...java))) continue;
    if (host !== 'windows') return home;
    const found = await javaRelease(home);
    if (found.feature === '21' && found.x64) return home;
  }
  return '';
}

export async function hasAngle(directory, host = hleHost()) {
  for (const name of HOST_FILES[host].angle) if (!await isFile(path.join(directory, name))) return false;
  return true;
}

export async function findSupportJdk(runtimeDirectory, host = hleHost()) {
  return jdkHome(path.join(depsDirectory(runtimeDirectory), 'jdk'), host);
}

export async function findSupportAngle(runtimeDirectory, host = hleHost()) {
  const directory = path.join(depsDirectory(runtimeDirectory), 'angle');
  return await hasAngle(directory, host) ? directory : '';
}

async function sha256File(file) {
  const hash = createHash('sha256');
  const handle = await fs.open(file, 'r');
  try {
    for await (const chunk of handle.readableWebStream()) hash.update(chunk);
  } finally { await handle.close(); }
  return hash.digest('hex');
}

export async function downloadPinned({ url, destination, sha256, size = 0, onProgress = () => {}, signal }) {
  await fs.mkdir(path.dirname(destination), { recursive: true });
  const part = destination + '.part';
  const response = await fetch(url, { redirect: 'follow', signal });
  if (!response.ok) throw new Error(`Download failed (${response.status}): ${url}`);
  const total = Number(response.headers.get('content-length')) || size || 0;
  let received = 0;
  const hasher = createHash('sha256');
  const file = createWriteStream(part);
  try {
    for await (const chunk of response.body) {
      signal?.throwIfAborted();
      hasher.update(chunk);
      received += chunk.length;
      if (!file.write(chunk)) await new Promise(resolve => file.once('drain', resolve));
      onProgress({ received, total });
    }
    await new Promise((resolve, reject) => file.end(error => error ? reject(error) : resolve()));
  } catch (error) {
    file.destroy();
    await fs.rm(part, { force: true }).catch(() => {});
    throw error;
  }
  const digest = hasher.digest('hex');
  if (sha256 && digest !== sha256) {
    await fs.rm(part, { force: true }).catch(() => {});
    throw new Error(`SHA-256 mismatch for ${path.basename(destination)}: ${digest}`);
  }
  if (sha256 && (await sha256File(part)) !== sha256) {
    await fs.rm(part, { force: true }).catch(() => {});
    throw new Error(`SHA-256 mismatch after writing ${path.basename(destination)}`);
  }
  await fs.rename(part, destination);
  return destination;
}

function runTar(archive, directory) {
  return new Promise((resolve, reject) => {
    const child = spawn('tar', ['-xzf', archive, '-C', directory], { stdio: ['ignore', 'ignore', 'pipe'] });
    let error = '';
    child.stderr.on('data', text => { error += text; });
    child.on('error', reject);
    child.on('exit', code => code === 0 ? resolve() : reject(new Error(error.trim() || `tar exited ${code}`)));
  });
}

async function findExtractedJdk(directory, host) {
  const entries = await fs.readdir(directory, { withFileTypes: true });
  for (const entry of entries) {
    const home = await jdkHome(path.join(directory, entry.name), host);
    if (home) return home;
  }
  return jdkHome(directory, host);
}

// Downloads and unpacking need room for the archive and what comes out of it.
// Said before the download, with the folder's name: setup lets the user choose it.
async function requireSpace(directory, bytes, what) {
  const { bavail, bsize } = await fs.statfs(directory);
  const free = Number(bavail) * Number(bsize);
  if (free < bytes) throw new Error(`${what} needs ${(bytes / 1024 ** 3).toFixed(1)} GB of free space in ${directory}, which has ${(free / 1024 ** 3).toFixed(1)} GB. Free some space or choose another folder.`);
}

export async function installTemurin({ runtimeDirectory, host = hleHost(), arch = hostArch(), onOutput = () => {}, onProgress = () => {}, signal } = {}) {
  const pack = pinnedPackage(TEMURIN_21, host, arch);
  if (!pack) throw new Error(`No Temurin 21 package for ${arch}.`);
  const deps = depsDirectory(runtimeDirectory);
  const downloads = path.join(deps, 'downloads');
  await fs.mkdir(downloads, { recursive: true });
  if (host === 'windows') await requireSpace(deps, 700 * 1024 ** 2, 'Java 21');
  const archive = path.join(downloads, path.basename(new URL(pack.url).pathname));
  onOutput(`Downloading Eclipse Temurin JDK ${TEMURIN_21.version} (${Math.round(pack.size / 1e6)} MB)…\n`);
  if (!await isFile(archive) || (pack.sha256 && await sha256File(archive) !== pack.sha256)) {
    await downloadPinned({ ...pack, destination: archive, signal, onProgress });
  }
  const staging = path.join(deps, 'jdk-staging');
  await fs.rm(staging, { recursive: true, force: true });
  await fs.mkdir(staging, { recursive: true });
  onOutput('Unpacking the JDK…\n');
  if (host === 'windows') await extractZip(archive, staging, { signal, limit: 1024 ** 3 });
  else await runTar(archive, staging);
  const home = await findExtractedJdk(staging, host);
  if (!home) throw new Error('The Temurin archive did not contain a JDK 21 home.');
  const target = path.join(deps, 'jdk');
  await fs.rm(target, { recursive: true, force: true });
  await fs.mkdir(path.dirname(target), { recursive: true });
  // Keep the JDK home itself (…/Contents/Home), not the outer bundle.
  await fs.cp(home, target, { recursive: true });
  await fs.rm(staging, { recursive: true, force: true });
  await fs.rm(archive, { force: true }).catch(() => {});
  if (!await jdkHome(target, host)) throw new Error('The installed JDK is incomplete.');
  onOutput(`JDK 21 is in ${target}\n`);
  return target;
}

export async function installAngle({ runtimeDirectory, host = hleHost(), arch = hostArch(), onOutput = () => {}, onProgress = () => {}, signal } = {}) {
  const pack = pinnedPackage(EMULATOR_ANGLE, host, arch), names = HOST_FILES[host].angle;
  if (!pack?.url) throw new Error(`No Android Emulator package for ${arch}.`);
  const deps = depsDirectory(runtimeDirectory);
  const downloads = path.join(deps, 'downloads');
  await fs.mkdir(downloads, { recursive: true });
  if (host === 'windows') await requireSpace(deps, 500 * 1024 ** 2, 'OpenGL ES support');
  const archive = path.join(downloads, path.basename(pack.url));
  onOutput(`Downloading Android Emulator libraries for OpenGL ES (${pack.size ? Math.round(pack.size / 1e6) + ' MB' : 'size unknown'})…\n`);
  const have = await isFile(archive) && (!pack.sha256 || await sha256File(archive) === pack.sha256);
  if (!have) await downloadPinned({ url: pack.url, destination: archive, sha256: pack.sha256, size: pack.size, signal, onProgress });
  const staging = path.join(deps, 'angle-staging');
  await fs.rm(staging, { recursive: true, force: true });
  onOutput('Keeping ANGLE from the emulator package…\n');
  await extractZip(archive, staging, {
    signal,
    entries: names.map(name => `emulator/lib64/gles_angle/${name}`),
    limit: 64 * 1024 ** 2,
  });
  const source = path.join(staging, 'emulator', 'lib64', 'gles_angle');
  const target = path.join(deps, 'angle');
  await fs.rm(target, { recursive: true, force: true });
  await fs.mkdir(target, { recursive: true });
  for (const name of names) {
    await fs.copyFile(path.join(source, name), path.join(target, name));
    await fs.chmod(path.join(target, name), 0o755);
  }
  await fs.rm(staging, { recursive: true, force: true });
  await fs.rm(archive, { force: true }).catch(() => {});
  if (!await findSupportAngle(runtimeDirectory, host)) throw new Error('ANGLE libraries were not extracted.');
  onOutput(`ANGLE is in ${target}\n`);
  return target;
}

export function isolateDeps(env = process.env) {
  return env.AXRB_HLE_ISOLATE_DEPS === '1';
}
