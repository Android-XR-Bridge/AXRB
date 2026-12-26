// Prints the folder of the JDK that releases for Windows are built with: exactly
// the Java the launcher installs (TEMURIN_21 in core/hle-deps.mjs), because
// java-base-patch.jar fits no other. One of this PC is used if it is that very
// version; else it is downloaded once, into out/hle-deps.
import fs from 'node:fs/promises';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { TEMURIN_21, depsDirectory, installTemurin, jdkHome } from './core/hle-deps.mjs';

const out = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '../out');
async function pinned(directory) {
  const home = await jdkHome(directory, 'windows', TEMURIN_21);
  // A JRE has no compiler.
  return home && await fs.access(path.join(home, 'bin/javac.exe')).then(() => home, () => '');
}
let jdk = '';
for (const directory of [process.env.AXRB_JDK, process.env.JAVA_HOME, process.env.JAVA_HOME_21_X64, path.join(depsDirectory(out), 'jdk')]) jdk ||= await pinned(directory);
jdk ||= await installTemurin({ runtimeDirectory: out, host: 'windows', arch: 'x64', onOutput: text => process.stderr.write(text) });
console.log(jdk);
