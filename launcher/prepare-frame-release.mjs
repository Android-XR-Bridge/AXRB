// Stages the resources of the Steam Frame build (electron-builder.frame.cjs,
// docs/steam_frame.md) in out/distribution/frame:
//   resources/runtime/      distribution.json only: the Frame reads APKs in
//                           JavaScript (core/apk-reader.mjs), no aapt2 or Python
//   resources/frame/java/   Eclipse Temurin 21 JRE, linux/aarch64, for OVRPort
//   resources/frame/frame-compat/  the OpenXR compatibility layer from
//                           out/frame/frame-compat (runtime/frame-compat)
//   resources/licenses/     license texts, including Temurin's
//   icons/                  PNG icons from assets/axrb.ico
// A missing compatibility layer becomes a placeholder the launcher reports,
// unless AXRB_REQUIRE_FRAME_ARTIFACTS=1. AXRB_SOURCE_ROOT points at the
// repository when this runs from a copy of the launcher.
import fs from 'node:fs/promises';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { execFile } from 'node:child_process';
import { promisify } from 'node:util';
import { downloadFile } from './core/download.mjs';
import { verify } from './core/setup.mjs';
import { icoPngImages } from './core/platform.mjs';
import { PLACEHOLDER_MARKER } from './core/waydroid.mjs';

const launcher = path.dirname(fileURLToPath(import.meta.url));
const source = path.resolve(process.env.AXRB_SOURCE_ROOT || path.dirname(launcher));
const output = path.resolve(process.env.AXRB_FRAME_STAGING || path.join(path.dirname(launcher), 'out/distribution/frame'));

// Eclipse Temurin 21 JRE for linux/aarch64 (Adoptium API, release jdk-21.0.13+9).
export const temurin = {
  release: 'jdk-21.0.13+9',
  url: 'https://github.com/adoptium/temurin21-binaries/releases/download/jdk-21.0.13%2B9/OpenJDK21U-jre_aarch64_linux_hotspot_21.0.13_9.tar.gz',
  size: 51266660, sha256: 'b1734db7ade49c3f6acc6ae06233b8c2dd90e3e2f00f67000ae1c972aaa64d8c',
};
const temurinHosts = ['github.com', 'objects.githubusercontent.com', 'release-assets.githubusercontent.com'];

export const compatFiles = ['libaxrb_frame_compat.so', 'axrb_frame_compat.json'];
export async function stageCompatLayer(root, directory, { env = process.env } = {}) {
  const from = env.AXRB_FRAME_COMPAT || path.join(root, 'out/frame/frame-compat');
  await fs.mkdir(directory, { recursive: true });
  const report = [];
  for (const name of compatFiles) {
    const file = path.join(from, name);
    const bytes = await fs.readFile(file).catch(() => null);
    const real = bytes?.length && !bytes.subarray(0, 512).toString('latin1').includes(PLACEHOLDER_MARKER);
    if (real) { await fs.writeFile(path.join(directory, name), bytes); report.push({ name, from: file, placeholder: false }); continue; }
    if (env.AXRB_REQUIRE_FRAME_ARTIFACTS === '1') throw new Error(`${name} not found in ${from} (build runtime/frame-compat, or set AXRB_FRAME_COMPAT).`);
    await fs.writeFile(path.join(directory, name), `${PLACEHOLDER_MARKER}: this AXRB build was made without ${name} (runtime/frame-compat). Rebuild with it.\n`);
    report.push({ name, from: '', placeholder: true, searched: from });
  }
  return report;
}

async function main() {
  const resources = path.join(output, 'resources'), runtime = path.join(resources, 'runtime'), frame = path.join(resources, 'frame');
  await fs.rm(output, { recursive: true, force: true });
  await fs.mkdir(runtime, { recursive: true });
  await fs.writeFile(path.join(runtime, 'distribution.json'), JSON.stringify({ version: 1, platform: 'frame', sha256: {} }, null, 2));

  const archive = path.join(path.dirname(output), `temurin-${temurin.release}-jre-aarch64.tar.gz`);
  if (!await verify(archive, temurin)) await downloadFile({ ...temurin, destination: archive, validate: value => {
    const url = new URL(value);
    if (url.protocol !== 'https:' || !temurinHosts.includes(url.hostname)) throw new Error('Unexpected Temurin download host');
  } });
  if (!await verify(archive, temurin)) throw new Error('Temurin JRE checksum mismatch');
  const java = path.join(frame, 'java');
  await fs.mkdir(java, { recursive: true });
  // GNU tar keeps the archive's modes and links; the JRE's top folder is dropped.
  await promisify(execFile)('tar', ['-xzf', archive, '-C', java, '--strip-components=1']);
  const release = await fs.readFile(path.join(java, 'release'), 'utf8');
  if (!/JAVA_VERSION="21\./.test(release) || !/OS_ARCH="aarch64"/.test(release)) throw new Error('The Temurin archive is not a Java 21 aarch64 runtime.');

  const compat = await stageCompatLayer(source, path.join(frame, 'frame-compat'));
  await fs.writeFile(path.join(output, 'frame-artifacts.json'), JSON.stringify({ temurin: temurin.release, compat }, null, 2));

  const licenses = path.join(resources, 'licenses');
  await fs.cp(path.join(launcher, 'licenses'), licenses, { recursive: true });
  await fs.cp(path.join(source, 'licenses'), licenses, { recursive: true });
  await fs.copyFile(path.join(source, 'LICENSE'), path.join(licenses, 'AXRB-LICENSE.txt'));
  await fs.copyFile(path.join(launcher, 'LICENSE'), path.join(licenses, 'AXRB-launcher-GPL-3.0.txt'));
  await fs.copyFile(path.join(launcher, 'THIRD_PARTY_NOTICES.md'), path.join(licenses, 'THIRD_PARTY_NOTICES.md'));
  // Temurin's own terms (GPLv2 with the Classpath Exception) and notices.
  await fs.mkdir(path.join(licenses, 'temurin'), { recursive: true });
  for (const name of ['NOTICE', 'LICENSE']) await fs.copyFile(path.join(java, name), path.join(licenses, 'temurin', name)).catch(() => {});
  await fs.cp(path.join(java, 'legal'), path.join(licenses, 'temurin/legal'), { recursive: true, dereference: true }).catch(() => {});
  async function npmLicenses(directory) {
    for (const item of await fs.readdir(directory, { withFileTypes: true })) {
      if (item.name.startsWith('.')) continue;
      const file = path.join(directory, item.name);
      if (item.isDirectory()) await npmLicenses(file);
      else if (/^(license|copying|notice)(\.|$)/i.test(item.name)) {
        const target = path.join(licenses, 'npm', path.relative(path.join(launcher, 'node_modules'), file));
        await fs.mkdir(path.dirname(target), { recursive: true }); await fs.copyFile(file, target);
      }
    }
  }
  await npmLicenses(path.join(launcher, 'node_modules'));

  const icons = path.join(output, 'icons');
  await fs.mkdir(icons, { recursive: true });
  for (const { size, png } of icoPngImages(await fs.readFile(path.join(launcher, 'assets/axrb.ico')))) await fs.writeFile(path.join(icons, `${size}x${size}.png`), png);

  console.log(`Prepared ${output}`);
  console.log(`  Java: Temurin ${temurin.release} (linux/aarch64)`);
  for (const item of compat) console.log(`  ${item.name}: ${item.placeholder ? 'PLACEHOLDER' : item.from}`);
  const missing = compat.filter(item => item.placeholder);
  if (missing.length) {
    const bar = '!'.repeat(78);
    console.warn(`\n${bar}\n!! WARNING: the Steam Frame OpenXR compatibility layer is missing; staged PLACEHOLDERS for:\n${missing.map(item => `!!   ${item.name} (searched ${item.searched})`).join('\n')}\n!! The launcher runs, but refuses to patch games for the Frame until it has the layer.\n${bar}\n`);
  }
}

if (process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url)) await main();
