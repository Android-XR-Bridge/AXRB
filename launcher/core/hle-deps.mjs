// First-launch downloads for the macOS HLE runtime. MoltenVK is Apache-2.0 and
// is bundled with the app. The JDK is Eclipse Temurin 21 (GPLv2 with Classpath
// Exception). ANGLE comes from Google's Android Emulator package: the user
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

export const TEMURIN_21 = {
  version: '21.0.13.1+2',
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
};

// Pinned emulator packages that carry ANGLE's Metal libraries. Only those two
// dylibs are kept. Update the pin together with a new SHA-256.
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
};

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

export async function jdkHome(directory) {
  if (!directory) return '';
  for (const home of [directory, path.join(directory, 'Contents', 'Home')]) {
    if (await isFile(path.join(home, 'lib', 'server', 'libjvm.dylib')) && await isFile(path.join(home, 'bin', 'java'))) return home;
  }
  return '';
}

export async function findSupportJdk(runtimeDirectory) {
  return jdkHome(path.join(depsDirectory(runtimeDirectory), 'jdk'));
}

export async function findSupportAngle(runtimeDirectory) {
  const directory = path.join(depsDirectory(runtimeDirectory), 'angle');
  if (await isFile(path.join(directory, 'libEGL.dylib')) && await isFile(path.join(directory, 'libGLESv2.dylib'))) return directory;
  return '';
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

async function findExtractedJdk(directory) {
  const entries = await fs.readdir(directory, { withFileTypes: true });
  for (const entry of entries) {
    const home = await jdkHome(path.join(directory, entry.name));
    if (home) return home;
  }
  return jdkHome(directory);
}

export async function installTemurin({ runtimeDirectory, arch = hostArch(), onOutput = () => {}, onProgress = () => {}, signal } = {}) {
  const pack = TEMURIN_21.packages[arch];
  if (!pack) throw new Error(`No Temurin 21 package for ${arch}.`);
  const deps = depsDirectory(runtimeDirectory);
  const downloads = path.join(deps, 'downloads');
  await fs.mkdir(downloads, { recursive: true });
  const archive = path.join(downloads, path.basename(new URL(pack.url).pathname));
  onOutput(`Downloading Eclipse Temurin JDK ${TEMURIN_21.version} (${Math.round(pack.size / 1024 / 1024)} MB)…\n`);
  if (!await isFile(archive) || (pack.sha256 && await sha256File(archive) !== pack.sha256)) {
    await downloadPinned({ ...pack, destination: archive, signal, onProgress });
  }
  const staging = path.join(deps, 'jdk-staging');
  await fs.rm(staging, { recursive: true, force: true });
  await fs.mkdir(staging, { recursive: true });
  onOutput('Unpacking the JDK…\n');
  await runTar(archive, staging);
  const home = await findExtractedJdk(staging);
  if (!home) throw new Error('The Temurin archive did not contain a JDK 21 home.');
  const target = path.join(deps, 'jdk');
  await fs.rm(target, { recursive: true, force: true });
  await fs.mkdir(path.dirname(target), { recursive: true });
  // Keep the JDK home itself (…/Contents/Home), not the outer bundle.
  await fs.cp(home, target, { recursive: true });
  await fs.rm(staging, { recursive: true, force: true });
  await fs.rm(archive, { force: true }).catch(() => {});
  if (!await jdkHome(target)) throw new Error('The installed JDK is incomplete.');
  onOutput(`JDK 21 is in ${target}\n`);
  return target;
}

export async function installAngle({ runtimeDirectory, arch = hostArch(), onOutput = () => {}, onProgress = () => {}, signal } = {}) {
  const pack = EMULATOR_ANGLE.packages[arch];
  if (!pack?.url) throw new Error(`No Android Emulator package for ${arch}.`);
  const deps = depsDirectory(runtimeDirectory);
  const downloads = path.join(deps, 'downloads');
  await fs.mkdir(downloads, { recursive: true });
  const archive = path.join(downloads, path.basename(pack.url));
  onOutput(`Downloading Android Emulator libraries for OpenGL ES (${pack.size ? Math.round(pack.size / 1024 / 1024) + ' MB' : 'size unknown'})…\n`);
  const have = await isFile(archive) && (!pack.sha256 || await sha256File(archive) === pack.sha256);
  if (!have) await downloadPinned({ url: pack.url, destination: archive, sha256: pack.sha256, size: pack.size, signal, onProgress });
  const staging = path.join(deps, 'angle-staging');
  await fs.rm(staging, { recursive: true, force: true });
  onOutput('Keeping ANGLE (libEGL, libGLESv2) from the emulator package…\n');
  await extractZip(archive, staging, {
    signal,
    entries: ['emulator/lib64/gles_angle/libEGL.dylib', 'emulator/lib64/gles_angle/libGLESv2.dylib'],
    limit: 64 * 1024 ** 2,
  });
  const source = path.join(staging, 'emulator', 'lib64', 'gles_angle');
  const target = path.join(deps, 'angle');
  await fs.rm(target, { recursive: true, force: true });
  await fs.mkdir(target, { recursive: true });
  for (const name of ['libEGL.dylib', 'libGLESv2.dylib']) {
    await fs.copyFile(path.join(source, name), path.join(target, name));
    await fs.chmod(path.join(target, name), 0o755);
  }
  await fs.rm(staging, { recursive: true, force: true });
  await fs.rm(archive, { force: true }).catch(() => {});
  if (!await findSupportAngle(runtimeDirectory)) throw new Error('ANGLE libraries were not extracted.');
  onOutput(`ANGLE is in ${target}\n`);
  return target;
}

export function isolateDeps(env = process.env) {
  return env.AXRB_HLE_ISOLATE_DEPS === '1';
}
