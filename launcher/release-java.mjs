// Prints the folder of the JDK that releases for Windows are built with, and get
// their Java from: TEMURIN_21 in core/hle-deps.mjs. One of this PC is used if it is
// that very version; else it is downloaded once, into out/hle-deps.
// --sources DIR: downloads the source archive of that Java into DIR instead, which
// a release has to offer beside the setup.
import fs from 'node:fs/promises';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { TEMURIN_21, depsDirectory, downloadPinned, installTemurin, javaRelease, sameJava } from './core/hle-deps.mjs';

const out = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '../out');
// jlink tells a JDK from a JRE.
const pinned = async directory => directory && sameJava(await javaRelease(directory), TEMURIN_21) &&
  await fs.access(path.join(directory, 'bin/jlink.exe')).then(() => directory, () => '');
if (process.argv[2] === '--sources') {
  console.log(await downloadPinned({ ...TEMURIN_21.sources, destination: path.resolve(process.argv[3], path.basename(TEMURIN_21.sources.url)) }));
} else {
  let jdk = '';
  for (const directory of [process.env.AXRB_JDK, process.env.JAVA_HOME, process.env.JAVA_HOME_21_X64, path.join(depsDirectory(out), 'jdk')]) jdk ||= await pinned(directory);
  console.log(jdk || await installTemurin({ runtimeDirectory: out, host: 'windows', arch: 'x64', onOutput: text => process.stderr.write(text) }));
}
