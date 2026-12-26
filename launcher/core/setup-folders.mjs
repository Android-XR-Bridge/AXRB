// The two folders first-run setup lets the user choose on Windows, for both
// ways to play there (hle.mjs, direct-setup.mjs): the runtime's data and the
// downloaded games.
import fs from 'node:fs/promises';
import path from 'node:path';
import { buildProfile } from './build-profile.mjs';
import { outsideProgram, portableOutput } from './portable.mjs';

export function checkedFolders(setup, { directory, runtimeDirectory, downloadDirectory } = {}) {
  let selected = setup.directory;
  if (directory) {
    if (typeof directory !== 'string' || !path.isAbsolute(directory) || /[\r\n]/.test(directory)) throw new Error('Choose an absolute data folder.');
    selected = path.join(directory, buildProfile.runtimeDirectory);
  }
  if (runtimeDirectory !== undefined) selected = runtimeDirectory;
  const downloads = downloadDirectory ?? setup.status.downloadDirectory;
  for (const [label, value] of [['runtime data', selected], ['game downloads', downloads]]) {
    if (value === undefined && label === 'game downloads') continue;
    if (typeof value !== 'string' || !path.isAbsolute(value) || /[\r\n\0]/.test(value))
      throw new Error(`Choose an absolute ${label} folder.`);
    portableOutput(setup.portableRoot, value);
    outsideProgram(setup.programRoot, value);
  }
  return { selected, downloads };
}

// prepare(selected) runs once the folder exists and before it is saved.
export async function useFolders(setup, { selected, downloads }, prepare = async () => {}) {
  if (downloads) await fs.mkdir(downloads, { recursive: true });
  await setup.select(selected);
  await fs.mkdir(selected, { recursive: true });
  await prepare(selected);
  setup.directory = selected;
  setup.environment();
  const previousDownloads = setup.runtime?.settings?.downloadDir;
  if (downloads) setup.runtime.settings.downloadDir = downloads;
  try { await setup.save(selected, new Set()); }
  catch (error) { if (downloads) setup.runtime.settings.downloadDir = previousDownloads; throw error; }
  setup.status.downloadDirectory = downloads;
}
