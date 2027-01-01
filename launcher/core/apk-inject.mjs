// Adds files to a copy of an APK without recompressing it: the entries are
// copied as they are, the new files are stored after them, and a new central
// directory is written. An APK signing block is dropped (the signature no
// longer matches; OVRPort re-signs). Used for the Steam Frame's OpenXR
// compatibility layer (docs/steam_frame.md), which goes in before OVRPort.
import fs from 'node:fs/promises';
import { createReadStream, createWriteStream } from 'node:fs';
import { pipeline } from 'node:stream/promises';
import { crc32 } from 'node:zlib';

const EOCD = 0x06054b50, CENTRAL = 0x02014b50, LOCAL = 0x04034b50;
const SIGNING_MAGIC = Buffer.from('APK Sig Block 42', 'latin1');

async function readAt(handle, position, length) {
  const buffer = Buffer.alloc(length);
  const { bytesRead } = await handle.read(buffer, 0, length, position);
  return buffer.subarray(0, bytesRead);
}

export async function readCentralDirectory(file) {
  const handle = await fs.open(file);
  try {
    const { size } = await handle.stat();
    const tail = await readAt(handle, Math.max(0, size - 65557), Math.min(size, 65557));
    let eocd = -1;
    for (let at = tail.length - 22; at >= 0; at--) if (tail.readUInt32LE(at) === EOCD) { eocd = at; break; }
    if (eocd < 0) throw new Error('The APK is not a ZIP archive.');
    const count = tail.readUInt16LE(eocd + 10), cdSize = tail.readUInt32LE(eocd + 12), cdOffset = tail.readUInt32LE(eocd + 16);
    if (count === 0xffff || cdSize === 0xffffffff || cdOffset === 0xffffffff) throw new Error('ZIP64 APKs (over 4 GB) are not supported for the Steam Frame.');
    const directory = await readAt(handle, cdOffset, cdSize);
    const records = [];
    for (let at = 0; at < directory.length;) {
      if (directory.readUInt32LE(at) !== CENTRAL) throw new Error('The APK has a damaged central directory.');
      const length = 46 + directory.readUInt16LE(at + 28) + directory.readUInt16LE(at + 30) + directory.readUInt16LE(at + 32);
      const name = directory.toString('utf8', at + 46, at + 46 + directory.readUInt16LE(at + 28));
      records.push({ name, raw: directory.subarray(at, at + length) });
      at += length;
    }
    if (records.length !== count) throw new Error('The APK central directory does not match its entry count.');
    // The v2+ signing block sits right before the central directory.
    let dataEnd = cdOffset;
    if (cdOffset >= 32) {
      const footer = await readAt(handle, cdOffset - 24, 24);
      if (footer.subarray(8).equals(SIGNING_MAGIC)) {
        const blockSize = Number(footer.readBigUInt64LE(0));
        const start = cdOffset - blockSize - 8;
        if (start >= 0) dataEnd = start;
      }
    }
    return { records, dataEnd, cdOffset, comment: tail.subarray(eocd + 22, eocd + 22 + tail.readUInt16LE(eocd + 20)) };
  } finally { await handle.close(); }
}

// files: [{ name, data: Buffer, align }]; align pads stored data (4096 for
// native libraries, which Android maps straight from the APK).
export async function injectFiles(input, output, files) {
  const { records, dataEnd, comment } = await readCentralDirectory(input);
  const replaced = new Set(files.map(file => file.name));
  const kept = records.filter(record => !replaced.has(record.name));
  await pipeline(createReadStream(input, { start: 0, end: dataEnd - 1 }), createWriteStream(output));
  const handle = await fs.open(output, 'r+');
  try {
    let offset = dataEnd;
    const central = kept.map(record => record.raw);
    const dosTime = 0, dosDate = (1 << 5) | 1; // 1980-01-01, deterministic
    for (const file of files) {
      const name = Buffer.from(file.name, 'utf8');
      const align = file.align || 4;
      const base = offset + 30 + name.length;
      const padding = (align - ((base + 4) % align)) % align;
      // Extra field 0xd935 (zipalign's) carries the alignment padding.
      const extra = Buffer.alloc(4 + padding);
      extra.writeUInt16LE(0xd935, 0); extra.writeUInt16LE(padding, 2);
      const checksum = crc32(file.data) >>> 0;
      const local = Buffer.alloc(30);
      local.writeUInt32LE(LOCAL, 0); local.writeUInt16LE(10, 4); local.writeUInt16LE(0x0800, 6); local.writeUInt16LE(0, 8);
      local.writeUInt16LE(dosTime, 10); local.writeUInt16LE(dosDate, 12); local.writeUInt32LE(checksum, 14);
      local.writeUInt32LE(file.data.length, 18); local.writeUInt32LE(file.data.length, 22);
      local.writeUInt16LE(name.length, 26); local.writeUInt16LE(extra.length, 28);
      const chunk = Buffer.concat([local, name, extra, file.data]);
      await handle.write(chunk, 0, chunk.length, offset);
      const record = Buffer.alloc(46);
      record.writeUInt32LE(CENTRAL, 0); record.writeUInt16LE(0x031e, 4); record.writeUInt16LE(10, 6); record.writeUInt16LE(0x0800, 8);
      record.writeUInt16LE(0, 10); record.writeUInt16LE(dosTime, 12); record.writeUInt16LE(dosDate, 14); record.writeUInt32LE(checksum, 16);
      record.writeUInt32LE(file.data.length, 20); record.writeUInt32LE(file.data.length, 24); record.writeUInt16LE(name.length, 28);
      record.writeUInt32LE((0o100644 << 16) >>> 0, 38); record.writeUInt32LE(offset, 42);
      central.push(Buffer.concat([record, name]));
      offset += chunk.length;
      if (offset > 0xffffffff) throw new Error('The APK would exceed 4 GB.');
    }
    const directory = Buffer.concat(central);
    const end = Buffer.alloc(22);
    end.writeUInt32LE(EOCD, 0); end.writeUInt16LE(central.length, 8); end.writeUInt16LE(central.length, 10);
    end.writeUInt32LE(directory.length, 12); end.writeUInt32LE(offset, 16); end.writeUInt16LE(comment.length, 20);
    const tail = Buffer.concat([directory, end, comment]);
    await handle.write(tail, 0, tail.length, offset);
    await handle.truncate(offset + tail.length);
  } finally { await handle.close(); }
}
