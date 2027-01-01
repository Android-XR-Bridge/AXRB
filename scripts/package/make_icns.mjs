// Builds launcher/assets/axrb.icns from the PNG images inside assets/axrb.ico.
import { execFileSync } from 'node:child_process';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { icoPngImages } from '../../launcher/core/platform.mjs';

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '../..');
const ico = path.join(root, 'launcher/assets/axrb.ico');
const icns = path.join(root, 'launcher/assets/axrb.icns');
const images = icoPngImages(fs.readFileSync(ico));
if (!images.length) throw new Error('axrb.ico has no PNG images');

const work = fs.mkdtempSync(path.join(os.tmpdir(), 'axrb-icns-'));
const iconset = path.join(work, 'axrb.iconset');
fs.mkdirSync(iconset);
const wanted = [
  [16, 'icon_16x16.png'], [32, 'icon_16x16@2x.png'], [32, 'icon_32x32.png'], [64, 'icon_32x32@2x.png'],
  [128, 'icon_128x128.png'], [256, 'icon_128x128@2x.png'], [256, 'icon_256x256.png'], [512, 'icon_256x256@2x.png'],
  [512, 'icon_512x512.png'], [1024, 'icon_512x512@2x.png'],
];
const largest = images[0];
for (const [size, name] of wanted) {
  const match = images.find(image => image.size === size) || largest;
  const dest = path.join(iconset, name);
  fs.writeFileSync(dest, match.png);
  if (match.size !== size) execFileSync('sips', ['-z', String(size), String(size), dest], { stdio: 'ignore' });
}
execFileSync('iconutil', ['-c', 'icns', iconset, '-o', icns]);
fs.rmSync(work, { recursive: true, force: true });
console.log(icns);
