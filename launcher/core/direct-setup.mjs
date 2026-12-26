import fs from 'node:fs/promises';
import path from 'node:path';
import os from 'node:os';
import { buildProfile } from './build-profile.mjs';
import { checkedFolders, useFolders } from './setup-folders.mjs';

// No emulator hardware/vendor probe, SDK installation, AVD discovery or ADB calls.
export class DirectSetup {
  constructor({ directory, runtime, select, save, changed, portableRoot,
    recommendedDirectory = directory, recommendedDownloadDirectory = runtime?.settings?.downloadDir,
    totalMemory = () => os.totalmem() }) {
    Object.assign(this, { directory, runtime, select, save, changed, totalMemory, portableRoot });
    this.status = { phase: 'checking', directory, recommendedDirectory, recommendedDownloadDirectory,
      downloadDirectory: runtime?.settings?.downloadDir || recommendedDownloadDirectory,
      directOnly: true, emulatorDisabled: true, active: false };
  }
  environment() { process.env.AXRB_DATA_HOME = path.join(this.directory, 'output'); }
  async inspect() {
    const receipt = await fs.readFile(path.join(this.directory, 'license-acceptance.json'), 'utf8').then(JSON.parse).catch(() => null);
    return { ready: receipt?.license === 'android-sdk-license' };
  }
  async check() {
    const { ready } = await this.inspect();
    const memoryGB = this.totalMemory() / 1024 ** 3;
    this.status = { ...this.status, memoryGB,
      phase: memoryGB < buildProfile.minimumMemoryGB ? 'unsupported' : ready ? 'ready' : 'install', directory: this.directory };
    this.changed();
    return this.status;
  }
  async start({ accepted, ...folders } = {}) {
    if (this.totalMemory() < buildProfile.minimumMemoryGB * 1024 ** 3)
      throw new Error(`AXRB-Emulatorless requires at least ${buildProfile.minimumMemoryGB} GB of system RAM.`);
    const chosen = checkedFolders(this, folders);
    if (accepted !== true) throw new Error('Accept the Android SDK license to use the Android system libraries.');
    await useFolders(this, chosen, selected => fs.writeFile(path.join(selected, 'license-acceptance.json'),
      JSON.stringify({ license: 'android-sdk-license', acceptedAt: new Date().toISOString() })));
    return this.check();
  }
  skipEmulator(options) { return this.start(options); }
  cancel() {}
}
