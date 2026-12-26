// The files with which installed launchers update themselves (core/updates.mjs):
// latest.yml has to name the setup beside it, and its size and checksum. Read with
// electron-updater's own parser, as those launchers do.
//   node verify-update-feed.cjs [FOLDER [VERSION]]
const fs = require('node:fs/promises');
const path = require('node:path');
const { createHash } = require('node:crypto');
const { parseUpdateInfo, resolveFiles } = require('electron-updater/out/providers/Provider.js');

async function verifyUpdateFeed(folder, version) {
  const setup = `AXRB-Emulatorless-Setup-${version}.exe`, file = path.join(folder, 'latest.yml');
  const info = parseUpdateInfo(await fs.readFile(file, 'utf8'), 'latest.yml', file);
  if (info.version !== version) throw new Error(`latest.yml offers version ${info.version} instead of ${version}.`);
  const files = resolveFiles(info, new URL('https://example.invalid/'));
  if (files.length !== 1 || files[0].url.pathname !== `/${setup}` || info.path !== setup) throw new Error(`latest.yml names other files than ${setup}.`);
  const bytes = await fs.readFile(path.join(folder, setup)), sha512 = createHash('sha512').update(bytes).digest('base64');
  if (files[0].info.sha512 !== sha512 || info.sha512 !== sha512 || files[0].info.size !== bytes.length) throw new Error(`latest.yml has another size or checksum than ${setup}.`);
  // With it an update downloads only the parts that changed.
  await fs.access(path.join(folder, `${setup}.blockmap`));
  return `${setup}: ${bytes.length} bytes, as latest.yml says.`;
}
module.exports = { verifyUpdateFeed };
if (require.main === module) verifyUpdateFeed(process.argv[2] || path.resolve(__dirname, '../out/releases'), process.argv[3] || require('./package.json').version)
  .then(console.log, error => { console.error(error.message); process.exitCode = 1; });
