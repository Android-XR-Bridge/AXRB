// Stand-in for axrb-container (direct/src/hle/container_tool.cpp) in
// tests/hle.test.mjs. It keeps its containers as <root>/<name>/container.json,
// records each call in FAKE_LOG ({ args, obb, env }) and answers like the tool:
// list/info --json print JSON, failures go to stderr with exit code 1.
// An app with textures and codeCache has these settings, which `set` changes.
// FAKE_EXIT: the exit code of `run` (default 0)
// FAKE_RUN_MS: how long `run` lasts without a `stop` (default 30000)
// FAKE_STUCK: `run` starts a second process, as the tool starts the game, writes
//   its id into that file and does not listen to `stop`
import fs from 'node:fs';
import path from 'node:path';
import { spawn } from 'node:child_process';

const given = process.argv.slice(2);
let root = '';
const words = [];
const options = {};
for (let i = 0; i < given.length; i++) {
  const word = given[i];
  if (word === '--json') options.json = true;
  else if (word.startsWith('--')) options[word.slice(2)] = given[++i];
  else words.push(word);
}
root = options.root;
const [command, what] = words;
const record = { args: given, env: { RINCAST_BRIDGE_SOCKET: process.env.RINCAST_BRIDGE_SOCKET, AXRB_ANGLE_DIR: process.env.AXRB_ANGLE_DIR, ANDROID_HOME: process.env.ANDROID_HOME, AXRB_XR_GAMEPLAY_WINDOW: process.env.AXRB_XR_GAMEPLAY_WINDOW } };
const obb = options['move-obb'];
if (obb) {
  record.obb = fs.readdirSync(obb, { recursive: true }).sort().map(name => [name, fs.statSync(path.join(obb, name)).isFile() ? fs.readFileSync(path.join(obb, name), 'utf8') : null]);
  const linked = record.obb.map(([name]) => path.join(obb, name)).find(file => fs.statSync(file).isFile() && fs.statSync(file).nlink > 1);
  if (linked) { console.error(`axrb-container: cannot move ${linked}: it is a link; --obb copies it`); process.exit(1); }
  fs.rmSync(obb, { recursive: true });  // moved into the container
}
if (process.env.AXRB_JDK) record.env.AXRB_JDK = process.env.AXRB_JDK;
fs.appendFileSync(process.env.FAKE_LOG, `${JSON.stringify(record)}\n`);
const fail = text => { console.error(`axrb-container: ${text}`); process.exit(1); };
const file = name => path.join(root, name, 'container.json');
const read = name => { try { return JSON.parse(fs.readFileSync(file(name), 'utf8')); } catch { return null; } };
// An APK here is a JSON file: { package, label, version, activity }.
const apk = p => JSON.parse(fs.readFileSync(p, 'utf8'));
const describe = (c, installed) => ({ ...(installed ? { name: c.package, directory: path.join(root, c.package), running: false } : {}),
  package: c.package, label: c.label, version: c.version, versionCode: 1, activity: c.activity, supported: true, profile: 'quest3', modules: ['xr'], textures: c.textures, codeCache: c.codeCache });

if (command === 'list') {
  const all = fs.existsSync(root) ? fs.readdirSync(root).map(read).filter(Boolean) : [];
  console.log(JSON.stringify(all.map(c => ({ name: c.package, package: c.package, label: c.label, version: c.version, running: false }))));
} else if (command === 'info') {
  const c = read(what);
  if (c) console.log(JSON.stringify(describe(c, true)));
  else if (fs.existsSync(what)) console.log(JSON.stringify(describe(apk(what), false)));
  else fail(`no container ${what}`);
} else if (command === 'install') {
  const c = apk(what);
  fs.mkdirSync(path.join(root, c.package, 'data'), { recursive: true });
  fs.writeFileSync(file(c.package), JSON.stringify(c));
  console.log(`installed ${c.package}`);
} else if (command === 'uninstall') {
  if (!read(what)) fail(`no container ${what}`);
  fs.rmSync(path.join(root, what), { recursive: true, force: true });
  console.log(`uninstalled ${what}`);
} else if (command === 'set') {
  const c = read(what);
  if (!c) fail(`no container ${what}`);
  if ('textures' in options) c.textures = options.textures || 'exact';
  if ('code-cache' in options) c.codeCache = options['code-cache'] || 'off';
  fs.writeFileSync(file(what), JSON.stringify(c));
} else if (command === 'stop') {
  if (!read(what)) fail(`no container ${what}`);
  fs.writeFileSync(path.join(root, what, 'stop'), '');
} else if (command === 'run') {
  if (!read(what)) fail(`no container ${what}`);
  console.log(`I/hle: ${what}: quest3 device, modules: xr`);
  console.error('I/rincast: connected to RinCast: Simulator');
  if (process.env.FAKE_STUCK) {
    const game = spawn(process.execPath, ['-e', 'setInterval(() => {}, 1000)'], { stdio: 'ignore', windowsHide: true });
    fs.writeFileSync(process.env.FAKE_STUCK, String(game.pid));
  }
  const stop = path.join(root, what, 'stop'), until = Date.now() + Number(process.env.FAKE_RUN_MS || 30000);
  const timer = setInterval(() => {
    if ((fs.existsSync(stop) && !process.env.FAKE_STUCK) || Date.now() > until) {
      clearInterval(timer);
      fs.rmSync(stop, { force: true });
      process.exit(Number(process.env.FAKE_EXIT || 0));
    }
  }, 20);
} else fail(`unknown command ${command}`);
