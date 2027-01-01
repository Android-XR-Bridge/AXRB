import os from 'node:os';
import { readFileSync } from 'node:fs';
import path from 'node:path';

// The launcher's host. Windows runs games in direct mode (axrb-direct.exe);
// Linux runs them in Waydroid through scripts/linux/axrb-waydroid
// (docs/linux_waydroid.md); macOS runs them in the HLE runtime through
// axrb-container (docs/macos_build.md). Everything else is treated like
// Windows, which keeps the Windows behaviour the default for every code path.
export function hostKind(platform = process.platform) {
  return platform === 'linux' ? 'linux' : platform === 'darwin' ? 'macos' : 'windows';
}
export const linuxHost = hostKind() === 'linux';
// macOS: games run in the HLE runtime (axrb-hle), installed into containers
// by axrb-container, with XR streamed to a headset by RinCast.
export const macHost = hostKind() === 'macos';

// The Steam Frame (docs/steam_frame.md) is Linux on ARM64 with SteamOS; its
// games run in Lepton instead of Waydroid. AXRB_PLATFORM=frame selects the
// Frame backend anywhere (for testing), AXRB_PLATFORM=linux forces Waydroid.
export function osReleaseId(text) {
  return /^ID=["']?([^"'\r\n]*)/m.exec(String(text ?? ''))?.[1]?.toLowerCase() || '';
}
export function hostVariant({ platform = process.platform, arch = process.arch, env = process.env, osRelease } = {}) {
  if (env.AXRB_PLATFORM === 'frame') return 'frame';
  if (hostKind(platform) === 'macos') return 'macos';
  if (hostKind(platform) !== 'linux') return 'windows';
  if (env.AXRB_PLATFORM === 'linux') return 'linux';
  if (arch !== 'arm64') return 'linux';
  let text = osRelease;
  if (text === undefined) { try { text = readFileSync('/etc/os-release', 'utf8'); } catch { text = ''; } }
  return osReleaseId(text) === 'steamos' ? 'frame' : 'linux';
}
export const frameHost = hostVariant() === 'frame';
// Linux with Waydroid: every Linux host that is not a Steam Frame.
export const waydroidHost = linuxHost && !frameHost;

// Windows bundles an embedded Python on PATH as python.exe. Linux has no
// `python` by default, but Waydroid itself is a Python 3 program, so python3
// is always present where the Linux build can run games. macOS has python3
// (the Command Line Tools or Homebrew), which the HLE build needs anyway.
export function pythonCommand(platform = process.platform) {
  return hostKind(platform) === 'windows' ? 'python' : 'python3';
}

// Per-user application data: %LOCALAPPDATA% on Windows, XDG data home on
// Linux, ~/Library/Application Support on macOS.
export function localDataDirectory(platform = process.platform, env = process.env, home = os.homedir()) {
  if (hostKind(platform) === 'macos') return path.join(home, 'Library/Application Support');
  if (hostKind(platform) !== 'linux') return env.LOCALAPPDATA;
  return env.XDG_DATA_HOME && path.isAbsolute(env.XDG_DATA_HOME) ? env.XDG_DATA_HOME : path.join(home, '.local/share');
}

// assets/axrb.ico stores every size as PNG. Linux window and desktop icons
// need PNG files, so they are taken from the same source instead of a second
// copy of the artwork. Returns [{ size, png }], largest first.
export function icoPngImages(buffer) {
  if (buffer.length < 6 || buffer.readUInt16LE(0) !== 0 || buffer.readUInt16LE(2) !== 1) throw new Error('Not an ICO file.');
  const images = [];
  for (let index = 0; index < buffer.readUInt16LE(4); index++) {
    const entry = 6 + 16 * index;
    if (entry + 16 > buffer.length) break;
    const size = buffer[entry] || 256, length = buffer.readUInt32LE(entry + 8), offset = buffer.readUInt32LE(entry + 12);
    const png = buffer.subarray(offset, offset + length);
    if (png.length === length && png.subarray(0, 8).equals(Buffer.from([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a]))) images.push({ size, png });
  }
  return images.sort((a, b) => b.size - a.size);
}
