// First-run setup of the Linux build: Waydroid must be installed by the
// player (a distribution package); AXRB then initializes the Android 16 image
// and installs the Digitalis bridge and the AXRB runtime through
// `axrb-waydroid setup`, which asks for root through pkexec. Nothing is
// downloaded from Google: the image comes from Waydroid's own OTA channel.
import fs from 'node:fs/promises';
import os from 'node:os';
import path from 'node:path';
import { buildProfile } from './build-profile.mjs';
import { portableOutput } from './portable.mjs';
import { MINIMUM_WAYDROID, checkResources, compareVersions, resourceProblem } from './waydroid.mjs';

const RECEIPT = 'waydroid-setup.json';

// Shown when Waydroid is missing or too old. Distribution packages lag behind
// upstream, so the upstream repository is the fallback for Debian/Ubuntu.
// adb is how the helper reaches Android inside the container.
export const waydroidInstallHelp = [
  { distro: 'Ubuntu / Debian', command: 'curl -s https://repo.waydro.id | sudo bash && sudo apt install waydroid adb' },
  { distro: 'Fedora', command: 'sudo dnf install waydroid android-tools' },
  { distro: 'Arch Linux', command: 'sudo pacman -S waydroid android-tools' },
  { distro: 'openSUSE', command: 'sudo zypper install waydroid android-tools' },
];

export class WaydroidSetup {
  constructor({ directory, runtime, cli, resources, select, save, changed, portableRoot, onOutput = () => {},
    recommendedDirectory = directory, recommendedDownloadDirectory = runtime?.settings?.downloadDir,
    totalMemory = () => os.totalmem(), env = process.env }) {
    Object.assign(this, { directory, runtime, cli, resources, select, save, changed, portableRoot, onOutput, totalMemory, env });
    this.controller = null; this.task = null;
    this.status = { backend: 'waydroid', phase: 'checking', directory, recommendedDirectory, recommendedDownloadDirectory,
      downloadDirectory: runtime?.settings?.downloadDir || recommendedDownloadDirectory,
      waydroid: null, minimumWaydroid: MINIMUM_WAYDROID, installHelp: waydroidInstallHelp,
      emulatorDisabled: true, active: false, logs: [] };
  }
  environment() { process.env.AXRB_DATA_HOME = path.join(this.directory, 'output'); }
  async receipt(directory = this.directory) {
    return fs.readFile(path.join(directory, RECEIPT), 'utf8').then(JSON.parse).catch(() => null);
  }
  async inspect() { return { ready: Boolean(await this.receipt()) }; }
  // Waydroid's own state, plus whether this build carries the files setup and
  // play need. Never changes the setup phase.
  async inspectWaydroid() {
    const resources = await checkResources(this.resources);
    const [probe, adb] = await Promise.all([this.cli.probe(), this.cli.probe({ command: this.cli.adb, args: ['version'] })]);
    const info = { installed: probe.installed, version: probe.version, supported: false, resources, adb: adb.installed,
      wayland: Boolean(this.env.WAYLAND_DISPLAY) || this.env.XDG_SESSION_TYPE === 'wayland', helperError: '' };
    if (!probe.installed) return info;
    if (resources.cli.state !== 'ok') info.helperError = resourceProblem(resources, ['cli']);
    else {
      try { Object.assign(info, await this.cli.status(), { installed: true }); }
      catch (error) { info.helperError = error.message; }
    }
    info.version ||= probe.version;
    info.supported = compareVersions(info.version, MINIMUM_WAYDROID) >= 0;
    delete info.raw;
    return info;
  }
  async check() {
    if (this.status.active) return this.status;
    const waydroid = await this.inspectWaydroid();
    const memoryGB = this.totalMemory() / 1024 ** 3;
    // A completed setup (the receipt) stays ready unless Waydroid now reports a
    // part missing, for example after `waydroid init -f` or a removed overlay.
    const configured = !waydroid.helperError && [waydroid.initialized, waydroid.bridge, waydroid.runtime].every(value => value !== false);
    const phase = memoryGB < buildProfile.minimumMemoryGB ? 'unsupported'
      : !waydroid.installed || !waydroid.adb ? 'waydroid-missing'
      : waydroid.version && !waydroid.supported ? 'waydroid-old'
      : (await this.receipt()) && configured ? 'ready' : 'install';
    this.status = { ...this.status, waydroid, memoryGB, phase, directory: this.directory };
    this.changed();
    return this.status;
  }
  log(text) {
    const lines = String(text).split(/\r?\n/).map(line => line.trimEnd()).filter(Boolean);
    if (!lines.length) return;
    this.status.logs = [...this.status.logs, ...lines].slice(-200);
    this.changed();
  }
  // Validates the request, then runs the helper in the background; progress
  // and the result arrive through status. image: 'a16' replaces Waydroid's
  // image and its data (needs confirmReplace when one is installed), 'keep'
  // reuses the installed image.
  async start({ runtimeDirectory, downloadDirectory, image = 'a16', confirmReplace = false } = {}) {
    if (this.status.active) throw new Error('Waydroid setup is already running.');
    if (this.totalMemory() < buildProfile.minimumMemoryGB * 1024 ** 3)
      throw new Error(`AXRB-Emulatorless requires at least ${buildProfile.minimumMemoryGB} GB of system RAM.`);
    const selected = runtimeDirectory ?? this.directory;
    const downloads = downloadDirectory ?? this.status.downloadDirectory;
    for (const [label, value] of [['runtime data', selected], ['game downloads', downloads]]) {
      if (typeof value !== 'string' || !path.isAbsolute(value) || /[\r\n\0]/.test(value)) throw new Error(`Choose an absolute ${label} folder.`);
      portableOutput(this.portableRoot, value);
    }
    if (!['a16', 'keep'].includes(image)) throw new Error('Choose whether to replace the Waydroid image.');
    const waydroid = await this.inspectWaydroid();
    if (!waydroid.installed) throw new Error('Install Waydroid first.');
    if (!waydroid.adb) throw new Error('Install adb first (android-tools); AXRB reaches Android in Waydroid through it.');
    if (waydroid.version && !waydroid.supported) throw new Error(`Waydroid ${waydroid.version} is too old; AXRB needs ${MINIMUM_WAYDROID} or later.`);
    const problem = resourceProblem(waydroid.resources, ['cli', 'bridge', 'runtimeApk']);
    if (problem) throw new Error(problem);
    // An image of unknown state may hold data, so only a known-empty Waydroid skips the confirmation.
    if (image === 'a16' && waydroid.initialized !== false && confirmReplace !== true)
      throw new Error('Confirm that the existing Waydroid image and its Android data will be replaced.');
    if (image === 'keep' && waydroid.initialized === false) throw new Error('Waydroid has no image to keep. Let AXRB install the Android 16 image.');
    await fs.mkdir(selected, { recursive: true });
    await fs.mkdir(downloads, { recursive: true });
    await this.select(selected);
    this.controller = new AbortController();
    this.status = { ...this.status, waydroid, phase: 'setup', active: true, error: '', logs: [], startedAt: Date.now() };
    this.changed();
    this.task = this.run({ selected, downloads, image }).finally(() => { this.task = null; this.controller = null; });
    return this.status;
  }
  async run({ selected, downloads, image }) {
    // The root half of setup cannot read an AppImage's FUSE mount, which only
    // its user may open, so the files it installs are handed over as copies.
    const staging = path.join(selected, 'waydroid-staging', 'setup');
    try {
      await fs.rm(staging, { recursive: true, force: true });
      await fs.mkdir(staging, { recursive: true });
      const bridge = path.join(staging, path.basename(this.resources.bridge)), runtimeApk = path.join(staging, path.basename(this.resources.runtimeApk));
      await fs.copyFile(this.resources.bridge, bridge);
      await fs.copyFile(this.resources.runtimeApk, runtimeApk);
      await this.cli.setup({ bridge, runtimeApk, image }, {
        signal: this.controller.signal,
        onOutput: (text, metadata) => { this.onOutput(text, metadata); this.log(text); } });
      await fs.rm(staging, { recursive: true, force: true }).catch(() => {});
      await fs.writeFile(path.join(selected, RECEIPT), JSON.stringify({ image, setupAt: new Date().toISOString() }));
      this.directory = selected;
      this.environment();
      const previous = this.runtime.settings.downloadDir;
      this.runtime.settings.downloadDir = downloads;
      try { await this.save(selected, new Set()); }
      catch (error) { this.runtime.settings.downloadDir = previous; throw error; }
      this.status = { ...this.status, active: false, downloadDirectory: downloads };
      await this.check();
    } catch (error) {
      await fs.rm(staging, { recursive: true, force: true }).catch(() => {});
      const cancelled = this.controller?.signal.aborted;
      this.status = { ...this.status, active: false, phase: cancelled ? 'cancelled' : 'error',
        error: cancelled ? 'Setup was cancelled. Waydroid may be partly set up; run setup again.' : error.message };
      this.changed();
    }
  }
  skipEmulator(options) { return this.start(options); }
  cancel() { this.controller?.abort(); }
}
