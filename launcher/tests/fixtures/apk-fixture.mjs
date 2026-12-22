// Builds small APKs for tests/frame.test.mjs: a binary AndroidManifest.xml
// (AXML), an optional resources.arsc, and any other entries, zipped with yazl.
import { createWriteStream } from 'node:fs';
import yazl from 'yazl';

const ANDROID = 'http://schemas.android.com/apk/res/android';
const IDS = { label: 0x01010001, icon: 0x01010002, name: 0x01010003, enabled: 0x0101000e, exported: 0x01010010, versionCode: 0x0101021b, versionName: 0x0101021c };
export const T = { REFERENCE: 0x01, STRING: 0x03, INT: 0x10, BOOLEAN: 0x12 };

function header(type, headerSize, size) { const b = Buffer.alloc(8); b.writeUInt16LE(type, 0); b.writeUInt16LE(headerSize, 2); b.writeUInt32LE(size, 4); return b; }
function stringPool(strings, utf8 = false) {
  const data = [], offsets = [];
  let length = 0;
  for (const text of strings) {
    offsets.push(length);
    let chunk;
    if (utf8) { const bytes = Buffer.from(text, 'utf8'); chunk = Buffer.concat([Buffer.from([text.length, bytes.length]), bytes, Buffer.from([0])]); }
    else { const chars = Buffer.from(text, 'utf16le'); const len = Buffer.alloc(2); len.writeUInt16LE(text.length); chunk = Buffer.concat([len, chars, Buffer.alloc(2)]); }
    data.push(chunk); length += chunk.length;
  }
  let body = Buffer.concat(data);
  if (body.length % 4) body = Buffer.concat([body, Buffer.alloc(4 - body.length % 4)]);
  const head = Buffer.alloc(20);
  head.writeUInt32LE(strings.length, 0); head.writeUInt32LE(0, 4); head.writeUInt32LE(utf8 ? 0x100 : 0, 8);
  head.writeUInt32LE(28 + strings.length * 4, 12); head.writeUInt32LE(0, 16);
  const table = Buffer.alloc(strings.length * 4);
  offsets.forEach((offset, index) => table.writeUInt32LE(offset, index * 4));
  const size = 28 + table.length + body.length;
  return Buffer.concat([header(0x0001, 28, size), head, table, body]);
}

// element: { tag, attrs: [{ name, android?, type, value }], children }
// value: a string for STRING, else a number. obfuscate blanks android names.
export function buildAxml(root, { obfuscate = false, utf8 = false } = {}) {
  const androidNames = [], strings = [];
  const walk = element => {
    for (const attr of element.attrs || []) if (attr.android && !androidNames.includes(attr.name)) androidNames.push(attr.name);
    (element.children || []).forEach(walk);
  };
  walk(root);
  // Resource-mapped names first, so their pool index matches the map.
  for (const name of androidNames) strings.push(obfuscate ? '' : name);
  const index = text => { let i = strings.indexOf(text, androidNames.length); if (i < 0) { strings.push(text); i = strings.length - 1; } return i; };
  const chunks = [];
  const nsPrefix = index('android'), nsUri = index(ANDROID);
  const element = node => {
    const attrs = (node.attrs || []).map(attr => {
      const b = Buffer.alloc(20);
      b.writeInt32LE(attr.android ? nsUri : -1, 0);
      b.writeUInt32LE(attr.android ? androidNames.indexOf(attr.name) : index(attr.name), 4);
      const raw = attr.type === T.STRING ? index(attr.value) : -1;
      b.writeInt32LE(raw, 8);
      b.writeUInt16LE(8, 12); b[14] = 0; b[15] = attr.type;
      b.writeUInt32LE(attr.type === T.STRING ? raw : attr.value >>> 0, 16);
      return b;
    });
    const start = Buffer.alloc(20);
    start.writeInt32LE(-1, 0); start.writeUInt32LE(index(node.tag), 4); start.writeUInt16LE(20, 8); start.writeUInt16LE(20, 10); start.writeUInt16LE(attrs.length, 12);
    const body = Buffer.concat([Buffer.alloc(8), start, ...attrs]);
    chunks.push(Buffer.concat([header(0x0102, 16, 8 + body.length), body]));
    (node.children || []).forEach(element);
    const end = Buffer.alloc(16); end.writeInt32LE(-1, 8); end.writeUInt32LE(index(node.tag), 12);
    chunks.push(Buffer.concat([header(0x0103, 16, 24), end]));
  };
  element(root);
  const ns = type => { const b = Buffer.alloc(16); b.writeUInt32LE(nsPrefix, 8); b.writeUInt32LE(nsUri, 12); return Buffer.concat([header(type, 16, 24), b]); };
  const map = Buffer.alloc(androidNames.length * 4);
  androidNames.forEach((name, i) => map.writeUInt32LE(IDS[name], i * 4));
  const body = Buffer.concat([stringPool(strings, utf8), header(0x0180, 8, 8 + map.length), map, ns(0x0100), ...chunks, ns(0x0101)]);
  return Buffer.concat([header(0x0003, 8, 8 + body.length), body]);
}

// types: [{ id, name, entries: [{ key, configs: [{ density, language, value: string }] }] }]
// Every value is a string (type STRING in the global pool). Package id 0x7f.
export function buildArsc(types) {
  const values = [], keys = [];
  const valueIndex = text => { let i = values.indexOf(text); if (i < 0) { values.push(text); i = values.length - 1; } return i; };
  const keyIndex = text => { let i = keys.indexOf(text); if (i < 0) { keys.push(text); i = keys.length - 1; } return i; };
  const typeChunks = [];
  for (const type of types) {
    const configs = new Map();
    type.entries.forEach((entry, entryIndex) => {
      keyIndex(entry.key);
      for (const config of entry.configs) {
        const id = `${config.density || 0}:${config.language || ''}`;
        if (!configs.has(id)) configs.set(id, { density: config.density || 0, language: config.language || '', items: new Map() });
        configs.get(id).items.set(entryIndex, config.value);
      }
    });
    for (const config of configs.values()) {
      const count = type.entries.length;
      const configBytes = Buffer.alloc(64);
      configBytes.writeUInt32LE(64, 0);
      configBytes.write(config.language.padEnd(2, '\0').slice(0, 2), 8, 'latin1');
      configBytes.writeUInt16LE(config.density, 14);
      const offsets = Buffer.alloc(count * 4, 0xff), entries = [];
      let at = 0;
      for (let i = 0; i < count; i++) {
        if (!config.items.has(i)) continue;
        offsets.writeUInt32LE(at, i * 4);
        const e = Buffer.alloc(16);
        e.writeUInt16LE(8, 0); e.writeUInt16LE(0, 2); e.writeUInt32LE(keyIndex(type.entries[i].key), 4);
        e.writeUInt16LE(8, 8); e[11] = T.STRING; e.writeUInt32LE(valueIndex(config.items.get(i)), 12);
        entries.push(e); at += 16;
      }
      const headerSize = 20 + 64;
      const head = Buffer.alloc(12);
      head[0] = type.id; head.writeUInt32LE(count, 4); head.writeUInt32LE(headerSize + offsets.length, 8);
      const body = Buffer.concat([head, configBytes, offsets, ...entries]);
      typeChunks.push(Buffer.concat([header(0x0201, headerSize, 8 + body.length), body]));
    }
  }
  const typeNames = []; for (const type of types) typeNames[type.id - 1] = type.name;
  const typePool = stringPool(typeNames.map(name => name || ''), true), keyPool = stringPool(keys, true);
  const packageHead = Buffer.alloc(280);
  packageHead.writeUInt32LE(0x7f, 0); packageHead.write('com.test', 4, 'utf16le');
  packageHead.writeUInt32LE(288, 260); packageHead.writeUInt32LE(types.length, 264); packageHead.writeUInt32LE(288 + typePool.length, 268); packageHead.writeUInt32LE(keys.length, 272);
  const packageBody = Buffer.concat([packageHead, typePool, keyPool, ...typeChunks]);
  const pkg = Buffer.concat([header(0x0200, 288, 8 + packageBody.length), packageBody]);
  const globalPool = stringPool(values, true);
  const count = Buffer.alloc(4); count.writeUInt32LE(1);
  return Buffer.concat([header(0x0002, 12, 12 + globalPool.length + pkg.length), count, globalPool, pkg]);
}

export function writeZip(file, entries) {
  return new Promise((resolve, reject) => {
    const zip = new yazl.ZipFile();
    for (const [name, data, compress = true] of entries) zip.addBuffer(Buffer.isBuffer(data) ? data : Buffer.from(data), name, { compress, mtime: new Date(2020, 0, 1) });
    zip.outputStream.pipe(createWriteStream(file)).on('close', resolve).on('error', reject);
    zip.end();
  });
}

// A Quest-style manifest: the VR activity, a launcher alias, or none.
export function questManifest({ packageName = 'com.test.game', versionCode = 42, versionName = '1.2.3', label = { type: T.STRING, value: 'Test Game' },
  icon, activities, split, obfuscate = false, utf8 = false } = {}) {
  const attrs = [{ name: 'package', type: T.STRING, value: packageName },
    { name: 'versionCode', android: true, type: T.INT, value: versionCode }, { name: 'versionName', android: true, type: T.STRING, value: versionName }];
  if (split) attrs.push({ name: 'split', type: T.STRING, value: split });
  const appAttrs = [{ name: 'label', android: true, ...label }];
  if (icon) appAttrs.push({ name: 'icon', android: true, type: T.REFERENCE, value: icon });
  const intent = (action, category) => ({ tag: 'intent-filter', children: [
    { tag: 'action', attrs: [{ name: 'name', android: true, type: T.STRING, value: action }] },
    { tag: 'category', attrs: [{ name: 'name', android: true, type: T.STRING, value: category }] }] });
  const children = (activities ?? [{ name: 'com.unity3d.player.UnityPlayerActivity', category: 'com.oculus.intent.category.VR' }]).map(activity => ({
    tag: activity.alias ? 'activity-alias' : 'activity',
    attrs: [{ name: 'name', android: true, type: T.STRING, value: activity.name },
      ...(activity.exported === false ? [{ name: 'exported', android: true, type: T.BOOLEAN, value: 0 }] : [])],
    children: [intent('android.intent.action.MAIN', activity.category)] }));
  return buildAxml({ tag: 'manifest', attrs, children: [{ tag: 'application', attrs: appAttrs, children }] }, { obfuscate, utf8 });
}
