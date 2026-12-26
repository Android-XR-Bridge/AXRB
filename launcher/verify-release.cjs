const fs = require('node:fs/promises');
const path = require('node:path');
const { createHash } = require('node:crypto');
const directRuntimeFiles = require('./core/direct-runtime-files.cjs');
const { releaseProblems } = require('./core/hle-release-files.cjs');

// Every file as the staging recorded it, and none of them changed since.
async function verifyManifest(root, label) {
  const manifest = JSON.parse(await fs.readFile(path.join(root, 'distribution.json'), 'utf8'));
  for (const [name, expected] of Object.entries(manifest.sha256)) {
    if (createHash('sha256').update(await fs.readFile(path.join(root, name))).digest('hex') !== expected) throw new Error(`${label} staging is incomplete or changed: ${name}. Run prepare-release.mjs again.`);
  }
  return manifest;
}
async function files(directory, prefix = '') {
  const found = [];
  for (const entry of await fs.readdir(directory, { withFileTypes: true })) {
    if (entry.isDirectory()) found.push(...await files(path.join(directory, entry.name), `${prefix}${entry.name}/`));
    else found.push(prefix + entry.name);
  }
  return found;
}

module.exports = async (_context, packagedDirectory) => {
  await fs.access(path.join(__dirname, 'assets/quest-catalog.jar'));
  const resources = packagedDirectory ? path.join(packagedDirectory, 'resources') : path.resolve(__dirname, '../out/distribution/resources');
  const root = path.join(resources, 'runtime');
  const { windowsUsesHle } = await import('./core/build-profile.mjs');
  if (windowsUsesHle()) {
    const problems = releaseProblems(await files(resources));
    if (problems.length) throw new Error(`These are not the files of a release with the HLE runtime. Rebuild with scripts/build/installer.ps1.\n  ${problems.slice(0, 40).join('\n  ')}`);
    await verifyManifest(root, 'Launcher');
    await verifyManifest(path.join(resources, 'hle'), 'HLE runtime');
    const { TEMURIN_21, javaRelease, sameJava } = await import('./core/hle-deps.mjs');
    const java = await javaRelease(path.join(resources, 'hle/jdk'));
    if (!sameJava(java, TEMURIN_21)) throw new Error(`The package has Java ${java.version}, but releases have ${TEMURIN_21.version}. Rebuild with scripts/build/installer.ps1.`);
    return;
  }
  const manifest = await verifyManifest(root, 'Runtime');
  // New installations need the complete Direct runtime, not just whichever
  // files happened to be left in the staging tree by an earlier build.
  for (const name of [...directRuntimeFiles, 'tools/aapt2/aapt2.exe', 'tools/aapt2/NOTICE', 'scripts/run/android_tools.py']) {
    if (!manifest.sha256[name]) throw new Error(`Direct runtime missing from release: ${name}. Rebuild with scripts/build/installer.ps1.`);
  }
  await fs.access(path.join(root, 'tools/python/python.exe'));
  const layer = JSON.parse(await fs.readFile(path.join(root, 'out/gpu/Release/axrb_gpu_layer.json'), 'utf8'));
  if (layer.layer.library_path !== '.\\axrb_gpu_layer.dll') throw new Error('GPU layer path is not portable on the pinned emulator.');
};
