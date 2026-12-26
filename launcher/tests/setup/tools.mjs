// For check-setup.mjs: installs setups, drives launchers and their windows, and
// serves releases to them.
import { execFile, spawn } from 'node:child_process';
import { createReadStream, existsSync, readdirSync } from 'node:fs';
import fs from 'node:fs/promises';
import http from 'node:http';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { promisify } from 'node:util';

if (process.env.GITHUB_ACTIONS !== 'true') {
  console.error('This installs AXRB on this PC, replaces an installation that is there, and removes it. It runs on GitHub only.');
  process.exit(2);
}
export const run = promisify(execFile);
export const folder = path.resolve(process.argv[2]), result = path.join(folder, 'result');
await fs.mkdir(result, { recursive: true });
export const wait = ms => new Promise(resolve => setTimeout(resolve, ms));
export const log = [];
export function say(text) { log.push(text); console.log(text); }
export async function until(what, test, seconds = 60) {
  for (const end = Date.now() + seconds * 1000; Date.now() < end; await wait(300)) { const value = await test(); if (value) return value; }
  throw new Error(`Waited ${seconds} s in vain: ${what}`);
}
export const powershell = async (command, environment = {}) => (await run('powershell.exe', ['-NoProfile', '-NonInteractive', '-Command', `[Console]::OutputEncoding=[Text.UTF8Encoding]::new($false);${command}`],
  { env: { ...process.env, ...environment }, maxBuffer: 1 << 24 })).stdout.trim();
// What Windows lists under installed apps.
export async function installed() {
  const text = await powershell('ConvertTo-Json -Compress @(Get-ItemProperty HKCU:\\Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\* -ErrorAction SilentlyContinue | ? { $_.DisplayName -like "AXRB*" } | select DisplayName, DisplayVersion, UninstallString)');
  return JSON.parse(text || '[]').sort((a, b) => a.DisplayName.localeCompare(b.DisplayName));
}
export const programs = async directory => JSON.parse(await powershell('ConvertTo-Json -Compress @(Get-CimInstance Win32_Process | ? { $_.ExecutablePath -and $_.ExecutablePath.StartsWith($env:FOLDER, "OrdinalIgnoreCase") } | select ProcessId, ParentProcessId, Name, CommandLine)', { FOLDER: `${directory}\\` }) || '[]');
let pictures = 0;
// Waits for a window, reports what it says and presses a button.
export async function window(title, button = '', seconds = 60) {
  const args = ['-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', path.join(path.dirname(fileURLToPath(import.meta.url)), 'window.ps1'), '-Title', title, '-Seconds', String(seconds),
    '-Picture', path.join(result, `${String(++pictures).padStart(2, '0')} ${title}.png`), ...(button ? ['-Button', button] : [])];
  const { stdout } = await run('powershell.exe', args, { timeout: (seconds + 60) * 1000 });
  if (!stdout.trim()) return null;
  const seen = JSON.parse(stdout);
  say(`  window "${title}": ${seen.texts.join(' | ')} [${seen.buttons.join('] [')}]${button ? ` -> ${button}` : ''}`);
  return seen;
}
export const clean = Object.fromEntries(Object.entries(process.env).filter(([name]) => !/^(AXRB_|JAVA_HOME|ANDROID_)/i.test(name)));
export async function setup(file, args) {
  const start = Date.now();
  await run(file, args, { env: clean, windowsVerbatimArguments: true, timeout: 5 * 60 * 1000 });
  say(`  ${path.basename(file)} ${args.join(' ')}: ${Math.round((Date.now() - start) / 1000)} s`);
}

// A launcher whose page answers over the DevTools protocol.
export async function launch(program, name = 'AXRB-Emulatorless.exe', port = 9333) {
  let failure;
  spawn(path.join(program, name), [`--remote-debugging-port=${port}`], { detached: true, stdio: 'ignore', env: clean }).on('error', error => { failure = error; }).unref();
  const page = await until('the launcher\u2019s page', async () => {
    if (failure) throw failure;
    try { return (await (await fetch(`http://127.0.0.1:${port}/json/list`)).json()).find(target => target.type === 'page' && target.url.startsWith('file:')); } catch { return null; }
  }, 90);
  const socket = new WebSocket(page.webSocketDebuggerUrl), waiting = new Map();
  await new Promise((resolve, reject) => { socket.onopen = resolve; socket.onerror = reject; });
  socket.onmessage = event => { const answer = JSON.parse(event.data); waiting.get(answer.id)?.(answer); waiting.delete(answer.id); };
  let id = 0;
  const evaluate = expression => new Promise((resolve, reject) => {
    waiting.set(++id, ({ result: answer, error }) => {
      if (error || answer.exceptionDetails) reject(new Error(error?.message || answer.exceptionDetails.exception?.description || answer.exceptionDetails.text));
      else resolve(answer.result.value);
    });
    socket.send(JSON.stringify({ id, method: 'Runtime.evaluate', params: { expression, awaitPromise: true, returnByValue: true } }));
  });
  await until('the launcher\u2019s bridge', () => evaluate('Boolean(window.axrb)'));
  return {
    evaluate, async call(method, ...args) {
      const answer = await evaluate(`window.axrb.${method}(...${JSON.stringify(args)})`);
      if (!answer.ok) throw new Error(answer.error);
      return answer.value;
    },
    async close() { void evaluate('window.close()').catch(() => {}); await ended(program); },
  };
}
export const ended = (program, seconds = 60) => until(`the end of everything in ${program}`, async () => !(await programs(program)).length, seconds);

// Releases as GitHub would serve them. Counts what is downloaded.
export async function feed(directory, version) {
  const served = {};
  const server = http.createServer(async (request, response) => {
    const name = path.basename(decodeURIComponent(new URL(request.url, 'http://x').pathname));
    // The setup and blockmap of the installed version lie beside those of the new one.
    const file = [directory, ...(name === 'latest.yml' ? [] : [folder])].map(place => path.join(place, name)).find(existsSync);
    if (!file) { response.statusCode = 404; return response.end(); }
    if (name === 'latest.yml') {
      served[name] = (served[name] || 0) + 1;
      const text = await fs.readFile(file, 'utf8');
      return response.end(version ? text.replace(/^version: .*$/m, `version: ${version}`) : text);
    }
    const { size } = await fs.stat(file), range = /^bytes=(\d+)-(\d+)$/.exec(request.headers.range || '');
    const [start, end] = range ? [Number(range[1]), Math.min(Number(range[2]), size - 1)] : [0, size - 1];
    served[name] = (served[name] || 0) + end - start + 1;
    response.writeHead(range ? 206 : 200, { 'Content-Length': end - start + 1, 'Accept-Ranges': 'bytes', ...(range ? { 'Content-Range': `bytes ${start}-${end}/${size}` } : {}) });
    createReadStream(file, { start, end }).pipe(response);
  });
  await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
  return { served, close: () => { server.closeAllConnections(); server.close(); }, async use(program) {
    const file = path.join(program, 'resources/app-update.yml'), shipped = await fs.readFile(file, 'utf8');
    const cache = /^updaterCacheDirName: .*$/m.exec(shipped)[0];
    await fs.writeFile(file, `provider: generic\nurl: http://127.0.0.1:${server.address().port}/\nuseMultipleRangeRequest: false\n${cache}\n`);
    return shipped;
  } };
}
