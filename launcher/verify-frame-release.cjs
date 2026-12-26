// afterPack of the Steam Frame build (electron-builder.frame.cjs): the
// unpacked app must hold only ARM64 machine code, the bundled Java and the
// compatibility layer, and nothing of the Windows or x86_64 Linux builds.
const fs = require('node:fs/promises');
const path = require('node:path');

const EM_AARCH64 = 183;
// The ELF machine of a file, or null when it is not an ELF file.
async function elfMachine(file) {
  const handle = await fs.open(file);
  try {
    const { buffer, bytesRead } = await handle.read(Buffer.alloc(20), 0, 20, 0);
    if (bytesRead < 20 || buffer.readUInt32BE(0) !== 0x7f454c46) return null;
    return buffer[5] === 2 ? buffer.readUInt16BE(18) : buffer.readUInt16LE(18);
  } finally { await handle.close(); }
}
async function walk(directory, found = []) {
  for (const item of await fs.readdir(directory, { withFileTypes: true })) {
    const file = path.join(directory, item.name);
    if (item.isDirectory()) await walk(file, found);
    else if (item.isFile()) found.push(file);
  }
  return found;
}
module.exports = async context => {
  if (context.electronPlatformName !== 'linux') throw new Error('verify-frame-release.cjs checks Linux packages only.');
  const out = context.appOutDir, resources = path.join(out, 'resources');
  const files = await walk(out);
  const wrong = [], leaked = [];
  let elf = 0;
  for (const file of files) {
    const relative = path.relative(out, file);
    if (/\.(exe|dll|ps1)$/i.test(file) || /tools[\\/]aapt2/.test(relative)) leaked.push(relative);
    const machine = await elfMachine(file);
    if (machine === null) continue;
    elf++;
    if (machine !== EM_AARCH64) wrong.push(`${relative} (machine ${machine})`);
  }
  if (leaked.length) throw new Error(`Windows or x86_64 tools leaked into the Frame package: ${leaked.slice(0, 5).join(', ')}`);
  if (wrong.length) throw new Error(`Non-ARM64 binaries in the Frame package: ${wrong.slice(0, 10).join(', ')}`);
  const java = path.join(resources, 'frame/java/bin/java');
  if ((await elfMachine(java)) !== EM_AARCH64) throw new Error('The bundled Java is missing or not ARM64.');
  await fs.chmod(java, 0o755);
  const release = await fs.readFile(path.join(resources, 'frame/java/release'), 'utf8');
  const version = /JAVA_VERSION="([^"]+)"/.exec(release)?.[1];
  const placeholders = [];
  for (const name of ['libaxrb_frame_compat.so', 'axrb_frame_compat.json']) {
    const bytes = await fs.readFile(path.join(resources, 'frame/frame-compat', name));
    if (bytes.subarray(0, 512).toString('latin1').includes('AXRB-PLACEHOLDER')) placeholders.push(name);
  }
  if (context.packager.config.appId !== 'org.axrb.emulatorless') throw new Error('The Frame package must use the Emulatorless identity.');
  if (context.packager.config.publish || await fs.access(path.join(resources, 'app-update.yml')).then(() => true, () => false)) throw new Error('The update channel must remain disabled.');
  console.log(`Frame package: ${elf} ELF files, all ARM64; Java ${version}.`);
  if (placeholders.length) console.warn(`WARNING: the Frame package contains PLACEHOLDERS for ${placeholders.join(', ')}. Patching for the Frame will refuse to run.`);
};
