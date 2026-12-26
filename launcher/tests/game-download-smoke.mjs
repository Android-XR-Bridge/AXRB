import assert from 'node:assert/strict';
import fs from 'node:fs/promises';
import path from 'node:path';
import { ipcMain } from 'electron';

// The download dialog: the version list with device tags, required size,
// optional files and the request it sends. Meta's answers are fixtures; the dialog and IPC are real. Runs last:
// the replaced handlers stay replaced until the smoke run quits.
export async function gameDownloadSmoke(window, { state, persist, publicState }, directory) {
  const wc = window.webContents;
  const js = code => wc.executeJavaScript(code);
  const tick = () => new Promise(resolve => setTimeout(resolve, 60));
  async function check(code, message) {
    for (let i = 0; i < 100; i++) { if (await js(code)) return; await tick(); }
    throw new Error(message);
  }
  const optional = { 200: [{ id: '501', name: 'de.lang', size: 400 * 1024 ** 2, type: 'language' }, { id: '502', name: 'Audio_fr-FR.obb', size: 1.5 * 1024 ** 3, type: 'optional' }],
    100: [{ id: '511', name: 'de.lang', size: 300 * 1024 ** 2, type: 'language' }] };
  const requests = [];
  const replace = (name, callback) => { ipcMain.removeHandler(`axrb:${name}`); ipcMain.handle(`axrb:${name}`, async (_event, ...args) => ({ ok: true, value: await callback(...args) })); };
  replace('builds', () => [{ id: '200', version: '2.0', code: 20, created: 1760000000, channels: ['LIVE'], current: true },
    { id: '150', version: '1.5-test', code: 15, created: 1750000000, channels: [], current: false },
    { id: '100', version: '1.0', code: 10, created: 1740000000, channels: ['LIVE'], current: false }]);
  const tagged = { 200: ['EUREKA', 'PANTHER'], 150: [], 100: ['HOLLYWOOD', 'SEACLIFF', 'EUREKA', 'FUTURE_DEVICES'] };
  replace('buildDevices', (_id, ids) => Object.fromEntries(ids.map(id => [id, tagged[id]])));
  replace('downloadOptions', (_id, binaryId) => ({ binaryId, version: binaryId, files: 3, bytes: 2 * 1024 ** 3, optional: optional[binaryId] || [] }));
  replace('download', (...args) => { requests.push(args); return 'job'; });
  const game = { id: '777777', name: 'Download dialog fixture', source: 'meta' };
  state.put(game); await persist();
  try {
    // A fresh page: the tests before this one leave a filter in the library.
    wc.reload();
    await new Promise(resolve => wc.once('did-finish-load', resolve));
    await check(`Boolean(document.querySelector('#library-search'))`, 'Library did not load');
    wc.send('axrb:changed', { ...publicState(), signedIn: true, busy: false });
    await js(`document.querySelector('[data-nav="library"]').click()`);
    await check(`Boolean(document.querySelector('[data-game="777777"]'))`, 'Download fixture missing from library');
    await js(`document.querySelector('[data-game="777777"]').click()`);
    await check(`Boolean(document.querySelector('#details'))`, 'Game dialog did not open');
    await js(`Array.from(document.querySelectorAll('#details button')).find(b => b.textContent === 'Download').click()`);
    await check(`document.querySelector('[data-download-dialog]')?.dataset.step === 'version' && document.querySelectorAll('[data-build]').length === 2`, 'Version list must show the released versions');
    await check(`document.querySelector('[data-build="200"]').textContent.includes('Current') && document.querySelector('[data-build="200"] [data-devices]')?.textContent === 'Quest 3Quest 3S'`, 'Current version or its devices missing');
    await check(`document.querySelector('[data-build="100"] [data-devices]')?.textContent === 'Quest 2Quest ProQuest 3Future devices'`, 'Older version devices missing');
    await js(`document.querySelector('[data-show-unreleased]').click()`);
    await check(`document.querySelectorAll('[data-build]').length === 3 && document.querySelector('[data-build="150"]').textContent.includes('Never released') && document.querySelector('[data-build="150"]').textContent.includes('Not tagged')`, 'Unreleased upload not listed');
    await new Promise(resolve => setTimeout(resolve, 500));
    await fs.writeFile(path.join(directory, 'download-versions.png'), (await wc.capturePage()).toPNG());
    await js(`document.querySelector('[data-build="200"]').click()`);
    await check(`document.querySelector('[data-download-dialog]')?.dataset.step === 'files' && document.querySelectorAll('[data-download-dialog] [data-optional-file]').length === 2`, 'Download dialog did not list the optional files');
    await check(`document.querySelector('[data-chosen-build="200"] [data-devices]')?.textContent === 'Quest 3Quest 3S'`, 'Chosen version devices missing');
    await check(`document.querySelector('[data-required-files]')?.textContent === 'Required: 3 files, 2.0 GB'`, 'Required size missing');
    await check(`!document.querySelector('[data-download-dialog] [data-optional-file]:checked') && document.querySelector('[data-download-dialog]').textContent.includes('Total 2.0 GB')`, 'Optional files must start unselected');
    await js(`document.querySelector('[data-optional-file="502"]').click()`);
    await check(`document.querySelector('[data-download-dialog]').textContent.includes('Total 3.5 GB')`, 'Total did not include the chosen file');
    await js(`Array.from(document.querySelectorAll('[data-download-dialog] button')).find(b => b.textContent === 'Select all').click()`);
    await check(`document.querySelectorAll('[data-download-dialog] [data-optional-file]:checked').length === 2`, 'Select all did not select every optional file');
    // capturePage can return the previous frame right after a state change.
    await new Promise(resolve => setTimeout(resolve, 500));
    await fs.writeFile(path.join(directory, 'download-dialog.png'), (await wc.capturePage()).toPNG());
    await js(`Array.from(document.querySelectorAll('[data-download-dialog] button')).find(b => b.textContent === 'Versions').click()`);
    await check(`document.querySelector('[data-download-dialog]')?.dataset.step === 'version'`, 'Back to versions failed');
    await js(`document.querySelector('[data-build="100"]').click()`);
    await check(`document.querySelectorAll('[data-download-dialog] [data-optional-file]').length === 1 && document.querySelector('[data-optional-file="511"]').checked`, 'Selection did not carry over to the other version');
    await js(`Array.from(document.querySelectorAll('[data-download-dialog] button')).find(b => b.textContent === 'Download').click()`);
    await check(`!document.querySelector('[data-download-dialog]') && !document.querySelector('#details')`, 'Dialogs did not close after starting the download');
    assert.deepEqual(requests, [['777777', '100', ['511']]]);
    console.log('AXRB download dialog smoke passed: versions with devices, optional files and request.');
  } finally {
    state.data.games = state.data.games.filter(item => item.id !== game.id);
    await persist();
    wc.send('axrb:changed', publicState());
  }
}
