// Stages the resources of the Linux build (electron-builder.linux.cjs) in
// out/distribution/linux:
//   resources/runtime/   APK reader (Linux aapt2 + inspect_apk.py), as on Windows
//   resources/linux/     axrb-waydroid, axrb-host, digitalis-bridge.tar.gz,
//                        axrb-openxr-runtime.apk (docs/linux_waydroid.md, "Launcher")
//   resources/licenses/  license texts
//   icons/               PNG icons taken from assets/axrb.ico
// The Linux artifacts are built elsewhere. A missing one is replaced by a
// placeholder that names itself (the launcher reports it instead of running
// it), unless AXRB_REQUIRE_LINUX_ARTIFACTS=1. AXRB_SOURCE_ROOT points at the
// repository when this runs from a copy of the launcher (build_linux_launcher.sh).
import fs from 'node:fs/promises';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { createHash } from 'node:crypto';
import { extractZip } from './core/archive.mjs';
import { downloadFile } from './core/download.mjs';
import { verify } from './core/setup.mjs';
import { icoPngImages } from './core/platform.mjs';
import { PLACEHOLDER_MARKER } from './core/waydroid.mjs';

const launcher = path.dirname(fileURLToPath(import.meta.url));
const source = path.resolve(process.env.AXRB_SOURCE_ROOT || path.dirname(launcher));
const output = path.resolve(process.env.AXRB_LINUX_STAGING || path.join(path.dirname(launcher), 'out/distribution/linux'));

// The Linux build of the same aapt2 release the Windows launcher bundles.
export const aapt2Linux = {
  url: 'https://dl.google.com/dl/android/maven2/com/android/tools/build/aapt2/8.6.1-11315950/aapt2-8.6.1-11315950-linux.jar',
  size: 2174058, sha256: '955f14e61cac2e1d70a4703b1aa539ca4f348469ac64a155dcce47bda3de52c8',
};

// Where each bundled Linux file comes from: an AXRB_* override, else the
// first candidate that exists in the repository.
export function linuxArtifacts(root, env = process.env) {
  return [
    { name: 'axrb-waydroid', env: 'AXRB_WAYDROID_CLI', mode: 0o755, kind: 'python',
      candidates: ['scripts/linux/axrb-waydroid'] },
    { name: 'axrb-host', env: 'AXRB_LINUX_HOST', mode: 0o755, kind: 'shell',
      candidates: ['out/linux/host/axrb-host', 'out/linux/axrb-host', 'out/host-linux/axrb-host', 'out/host-linux/bin/axrb-host', 'host-linux/build/axrb-host'] },
    { name: 'digitalis-bridge.tar.gz', env: 'AXRB_DIGITALIS_BRIDGE', mode: 0o644, kind: 'data',
      candidates: ['out/linux/digitalis-bridge.tar.gz', 'out/digitalis/digitalis-bridge.tar.gz'] },
    { name: 'axrb-openxr-runtime.apk', env: 'AXRB_LINUX_RUNTIME_APK', mode: 0o644, kind: 'data',
      candidates: ['out/linux/axrb-openxr-runtime.apk'] },
  ].map(item => ({ ...item, override: env[item.env] || '', candidates: item.candidates.map(candidate => path.join(root, candidate)) }));
}

export function placeholder(item) {
  const reason = `${PLACEHOLDER_MARKER}: this AXRB build was made without ${item.name}. Rebuild with the Linux artifacts (docs/linux_waydroid.md).`;
  if (item.kind === 'python') return `#!/usr/bin/env python3\n# ${reason}\nimport json\nprint(json.dumps({"ok": False, "error": ${JSON.stringify(reason)}}))\nraise SystemExit(1)\n`;
  if (item.kind === 'shell') return `#!/bin/sh\n# ${reason}\necho ${JSON.stringify(reason)} >&2\nexit 1\n`;
  return `${reason}\n`;
}

async function present(file) {
  const stat = await fs.stat(file).catch(() => null);
  if (!stat?.isFile() || !stat.size) return false;
  const handle = await fs.open(file);
  try {
    const { buffer, bytesRead } = await handle.read(Buffer.alloc(512), 0, 512, 0);
    return !buffer.subarray(0, bytesRead).toString('latin1').includes(PLACEHOLDER_MARKER);
  } finally { await handle.close(); }
}

export async function stageLinuxArtifacts(root, directory, { env = process.env, log = console.log } = {}) {
  await fs.mkdir(directory, { recursive: true });
  const report = [];
  for (const item of linuxArtifacts(root, env)) {
    const target = path.join(directory, item.name);
    let from = '';
    if (item.override) {
      if (!await present(item.override)) throw new Error(`${item.env} points at ${item.override}, which is missing, empty or a placeholder.`);
      from = item.override;
    } else for (const candidate of item.candidates) if (await present(candidate)) { from = candidate; break; }
    if (from) {
      await fs.copyFile(from, target);
      report.push({ name: item.name, from, placeholder: false });
    } else {
      if (env.AXRB_REQUIRE_LINUX_ARTIFACTS === '1') throw new Error(`${item.name} not found (looked in ${item.candidates.join(', ')}; or set ${item.env}).`);
      await fs.writeFile(target, placeholder(item));
      report.push({ name: item.name, from: '', placeholder: true, searched: item.candidates });
    }
    await fs.chmod(target, item.mode);
  }
  return report;
}

async function main() {
  const resources = path.join(output, 'resources'), runtime = path.join(resources, 'runtime');
  await fs.rm(output, { recursive: true, force: true });
  await fs.mkdir(runtime, { recursive: true });
  const cache = path.join(path.dirname(output), 'aapt2-linux.jar');
  if (!await verify(cache, aapt2Linux)) await downloadFile({ ...aapt2Linux, destination: cache, validate: value => {
    if (value !== aapt2Linux.url) throw new Error('Unexpected APK reader download URL');
  } });
  if (!await verify(cache, aapt2Linux)) throw new Error('Linux APK reader checksum mismatch');
  await extractZip(cache, path.join(runtime, 'tools/aapt2'), { entries: ['aapt2', 'NOTICE'] });
  await fs.chmod(path.join(runtime, 'tools/aapt2/aapt2'), 0o755);
  const sha256 = {};
  for (const name of ['tools/aapt2/aapt2', 'tools/aapt2/NOTICE']) sha256[name] = createHash('sha256').update(await fs.readFile(path.join(runtime, name))).digest('hex');
  for (const [from, to] of [[path.join(launcher, 'inspect_apk.py'), 'launcher/inspect_apk.py'], [path.join(source, 'scripts/run/android_tools.py'), 'scripts/run/android_tools.py']]) {
    const bytes = await fs.readFile(from);
    await fs.mkdir(path.dirname(path.join(runtime, to)), { recursive: true });
    await fs.writeFile(path.join(runtime, to), bytes);
    sha256[to] = createHash('sha256').update(bytes).digest('hex');
  }
  await fs.writeFile(path.join(runtime, 'distribution.json'), JSON.stringify({ version: 1, platform: 'linux', sha256 }, null, 2));

  const report = await stageLinuxArtifacts(source, path.join(resources, 'linux'));
  await fs.writeFile(path.join(output, 'linux-artifacts.json'), JSON.stringify(report, null, 2));

  const licenses = path.join(resources, 'licenses');
  await fs.cp(path.join(launcher, 'licenses'), licenses, { recursive: true });
  await fs.cp(path.join(source, 'licenses'), licenses, { recursive: true });
  await fs.copyFile(path.join(runtime, 'tools/aapt2/NOTICE'), path.join(licenses, 'aapt2-NOTICE.txt'));
  await fs.copyFile(path.join(source, 'LICENSE'), path.join(licenses, 'AXRB-LICENSE.txt'));
  await fs.copyFile(path.join(launcher, 'LICENSE'), path.join(licenses, 'AXRB-launcher-GPL-3.0.txt'));
  await fs.copyFile(path.join(launcher, 'THIRD_PARTY_NOTICES.md'), path.join(licenses, 'THIRD_PARTY_NOTICES.md'));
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
  const missing = report.filter(item => item.placeholder);
  for (const item of report) console.log(`  ${item.name}: ${item.placeholder ? 'PLACEHOLDER' : item.from}`);
  if (missing.length) {
    const bar = '!'.repeat(78);
    console.warn(`\n${bar}\n!! WARNING: ${missing.length} Linux artifact(s) missing; staged PLACEHOLDERS for:\n${missing.map(item => `!!   ${item.name} (searched ${item.searched.join(', ')})`).join('\n')}\n!! The launcher runs, but reports these files as missing where they are needed
!! (setup needs the helper, bridge and runtime APK; Play needs the host).\n${bar}\n`);
  }
}

if (process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url)) await main();
