// afterPack of the Linux build (electron-builder.linux.cjs): checks the
// unpacked app before it goes into the AppImage and the deb.
const fs = require('node:fs/promises');
const path = require('node:path');
const { createHash } = require('node:crypto');
const { promisify } = require('node:util');
const execFile = promisify(require('node:child_process').execFile);

const linuxFiles = { 'axrb-waydroid': 0o755, 'axrb-host': 0o755, 'digitalis-bridge.tar.gz': 0o644, 'axrb-openxr-runtime.apk': 0o644 };

module.exports = async context => {
  if (context.electronPlatformName !== 'linux') throw new Error('verify-linux-release.cjs checks Linux packages only.');
  const resources = path.join(context.appOutDir, 'resources');
  const root = path.join(resources, 'runtime');
  const manifest = JSON.parse(await fs.readFile(path.join(root, 'distribution.json'), 'utf8'));
  for (const name of ['tools/aapt2/aapt2', 'launcher/inspect_apk.py', 'scripts/run/android_tools.py'])
    if (!manifest.sha256[name]) throw new Error(`Linux runtime missing from release: ${name}. Run prepare-linux-release.mjs.`);
  for (const [name, expected] of Object.entries(manifest.sha256))
    if (createHash('sha256').update(await fs.readFile(path.join(root, name))).digest('hex') !== expected) throw new Error(`Runtime staging is incomplete or changed: ${name}.`);
  // Nothing of the Windows build belongs in a Linux package.
  const leaked = [];
  async function walk(directory) {
    for (const item of await fs.readdir(directory, { withFileTypes: true })) {
      const file = path.join(directory, item.name);
      if (item.isDirectory()) await walk(file);
      else if (/\.(exe|dll|ps1)$/i.test(item.name)) leaked.push(path.relative(resources, file));
    }
  }
  await walk(resources);
  if (leaked.length) throw new Error(`Windows files leaked into the Linux package: ${leaked.slice(0, 5).join(', ')}`);
  await fs.chmod(path.join(root, 'tools/aapt2/aapt2'), 0o755);
  const placeholders = [];
  for (const [name, mode] of Object.entries(linuxFiles)) {
    const file = path.join(resources, 'linux', name);
    const stat = await fs.stat(file).catch(() => null);
    if (!stat?.isFile() || !stat.size) throw new Error(`Linux resource missing: resources/linux/${name}`);
    await fs.chmod(file, mode);
    const head = (await fs.readFile(file)).subarray(0, 512).toString('latin1');
    if (head.includes('AXRB-PLACEHOLDER')) placeholders.push(name);
  }
  if (context.packager.config.appId !== 'org.axrb.emulatorless') throw new Error('The Linux package must use the Emulatorless identity.');
  if (context.packager.config.publish || await fs.access(path.join(resources, 'app-update.yml')).then(() => true, () => false)) throw new Error('The update channel must remain disabled.');
  // The bundled APK reader must run without an SDK on PATH.
  const { stdout, stderr } = await execFile(path.join(root, 'tools/aapt2/aapt2'), ['version'], { env: { PATH: '/usr/bin:/bin' } });
  console.log(`Bundled Linux APK reader: ${(stdout || stderr).trim()}`);
  if (placeholders.length) console.warn(`WARNING: Linux package contains PLACEHOLDERS for ${placeholders.join(', ')}. The features that need them will report the missing file.`);
  else console.log('Linux resources verified: helper, host bridge, Digitalis bridge and runtime APK present.');
};
