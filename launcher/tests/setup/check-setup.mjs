// Installs the built setup, updates it to a higher version the way a player
// does, and removes it, on a machine that is thrown away afterwards: the
// "Windows setup" check on GitHub (.github/workflows/windows-setup.yml).
//   node check-setup.mjs FOLDER
// FOLDER holds the setup with its latest.yml and blockmap, the same of a higher
// version in next/, and app.apk (direct/tests/container/build_apps.py, "views",
// which counts its starts in its saved data). Pictures of the windows and the
// report go to FOLDER/result.
import assert from 'node:assert/strict';
import { existsSync, readdirSync } from 'node:fs';
import fs from 'node:fs/promises';
import path from 'node:path';
import { clean, ended, feed, folder, installed, launch, log, powershell, programs, result, run, say, setup, until, wait, window } from './tools.mjs';

const next = path.join(folder, 'next');
const version = async directory => /^version: (.*)$/m.exec(await fs.readFile(path.join(directory, 'latest.yml'), 'utf8'))[1];
const setupIn = directory => path.join(directory, readdirSync(directory).find(name => /^AXRB-Emulatorless-Setup-.*\.exe$/.test(name)));

async function checkSetup() {
  const first = await version(folder), second = await version(next);
  const program = 'C:\\AXRB test\\the program', data = 'C:\\AXRB test\\data', downloads = 'C:\\AXRB test\\downloads';
  const containers = path.join(data, 'AXRB-Emulatorless Runtime', 'containers'), app = 'axrb.test.views';
  const container = (...args) => run(path.join(program, 'resources/hle/bin/axrb-container.exe'), ['--root', containers, ...args], { env: { ...clean, AXRB_JDK: path.join(program, 'resources/hle/jdk') }, timeout: 180000 });
  const expected = [{ DisplayName: `AXRB-Emulatorless ${first}`, DisplayVersion: first }];
  const listed = async () => (await installed()).map(({ DisplayName, DisplayVersion }) => ({ DisplayName, DisplayVersion }));

  say(`== install ${first} into a folder of the player's choice`);
  await setup(setupIn(folder), ['/S', `/D=${program}`]);
  assert.deepEqual(await listed(), expected);
  const channel = await fs.readFile(path.join(program, 'resources/app-update.yml'), 'utf8');
  say(`  app-update.yml: ${channel.trim().split(/\r?\n/).join(', ')}`);

  say('== first start: folders, a setting, a game with saved data');
  let launcher = await launch(program);
  await assert.rejects(launcher.call('setupStart', { directory: program, downloadDirectory: downloads, skipAngle: true }), /outside the AXRB program folder/);
  await launcher.call('setupStart', { directory: data, downloadDirectory: downloads, skipAngle: true });
  assert.equal((await launcher.call('state')).setup.phase, 'ready');
  await launcher.call('gameplayWindow', false);
  await container('install', path.join(folder, 'app.apk'));
  // Plays the app through the launcher. It says how often it was started.
  const play = async times => {
    await launcher.call('sync');
    const game = (await launcher.call('state')).games.find(item => item.package === app);
    assert.equal(game?.installed, true);
    const text = async () => JSON.stringify(await launcher.call('diagnosticsRead'));
    await launcher.call('play', game.id, 'hle');
    await until(`start ${times} of the app`, async () => (await text()).includes(`RESULT runs=${times}`), 90).catch(async error => { say((await text()).slice(-6000)); throw error; });
    await launcher.call('stop');
    await until('the end of the app', async () => !(await launcher.call('state')).running);
    say(`  the app ran, start ${times}`);
  };
  await play(1);
  await launcher.close();
  // Everything that an update has to keep.
  const kept = async () => {
    const state = await until('the check at the start', async () => { const now = await launcher.call('state'); return now.setup.phase !== 'checking' && now; });
    return { games: state.games.map(({ id, package: name, installed: there, source }) => ({ id, name, there, source })), settings: state.settings, phase: state.setup.phase, directory: state.setup.directory };
  };
  const releases = await feed(next);
  await releases.use(program);

  say(`== the launcher offers ${second}: Later`);
  launcher = await launch(program);
  assert.ok(await window('AXRB update', 'Later'));
  const before = await kept();
  assert.equal(before.settings.gameplayWindow, false);
  await launcher.close();

  say('== again: Download and install');
  launcher = await launch(program);
  assert.ok(await window('AXRB update', 'Download and install'));
  const start = Date.now();
  assert.ok(await window('AXRB-Emulatorless Setup', '', 120), 'no window of the setup');
  say(`  the setup's window came after ${Math.round((Date.now() - start) / 1000)} s; downloaded: ${JSON.stringify(releases.served)}`);
  assert.ok(await window('AXRB-Emulatorless Setup', 'Finish', 180), 'the setup did not finish by itself');
  const restarted = await until('the new launcher', async () => (await programs(program)).find(item => item.Name === 'AXRB-Emulatorless.exe' && !item.CommandLine.includes('--type=')), 60);
  say(`  started again: ${restarted.CommandLine}`);
  assert.deepEqual(await listed(), [{ DisplayName: `AXRB-Emulatorless ${second}`, DisplayVersion: second }]);
  await wait(3000);
  await powershell(`(Get-Process -Id ${restarted.ProcessId}).CloseMainWindow()`);
  await ended(program);

  say('== after the update: library, settings, the game and its saved data');
  launcher = await launch(program);
  assert.deepEqual(await kept(), before);
  await play(2);
  await launcher.close();

  say('== an update while a game runs, which an earlier launcher left behind');
  const newer = await feed(next, '99.0.1');
  await newer.use(program);
  await container('run', app, '--detach');
  await until('the running game', async () => JSON.parse((await container('list', '--json')).stdout)[0].running);
  launcher = await launch(program);
  assert.ok(await window('AXRB update', 'Download and install'));
  const refused = await window('AXRB update ready', 'Install now', 120);
  assert.match(refused.texts.join(' '), /A game is still running/);
  assert.match((await window('AXRB update ready', 'Later')).texts.join(' '), /A game is still running/);
  assert.equal(JSON.parse((await container('list', '--json')).stdout)[0].running, true);
  await container('stop', app);
  await launcher.close();
  assert.equal((await listed())[0].DisplayVersion, second);

  say('== the same setup again, silently');
  await setup(setupIn(next), ['--updated', '/S', '--force-run']);
  const again = await until('the launcher after a silent update', async () => (await programs(program)).find(item => item.Name === 'AXRB-Emulatorless.exe' && !item.CommandLine.includes('--type=')), 60);
  await wait(3000);
  await powershell(`(Get-Process -Id ${again.ProcessId}).CloseMainWindow()`);
  await ended(program);
  launcher = await launch(program);
  assert.deepEqual(await kept(), before);
  await play(4);  // the game above was start 3
  await launcher.close();
  releases.close(); newer.close();

  say('== uninstall: the program goes, the games stay');
  const [{ UninstallString }] = await installed();
  await setup(/^"([^"]+)"/.exec(UninstallString)[1], ['/S']);
  await until('the end of the program folder', () => !existsSync(program), 120);
  // The uninstaller takes its entry off the list after that.
  await until('the end of the entry under installed apps', async () => !(await listed()).length, 30);
  for (const file of [path.join(containers, app), path.join(process.env.APPDATA, 'AXRB-Emulatorless')]) assert.ok(existsSync(file), file);
}

try {
  await checkSetup();
  say('passed');
} catch (error) {
  say(`FAILED: ${error.stack || error}`);
  await window('the screen', '', 0).catch(() => {});
  process.exitCode = 1;
} finally {
  await fs.writeFile(path.join(result, 'report.txt'), log.join('\n'));
}
process.exit();
