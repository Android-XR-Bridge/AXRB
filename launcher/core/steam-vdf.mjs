// Steam's KeyValues files. Text VDF (libraryfolders.vdf, appmanifest_*.acf,
// loginusers.vdf) is only read. Binary VDF (userdata/<id>/config/
// shortcuts.vdf) is read and written back byte for byte: every entry keeps its
// type, order and raw bytes, and a type this code does not know is refused
// instead of guessed.
import { crc32 } from 'node:zlib';

// --- text -------------------------------------------------------------------

export function parseTextVdf(text) {
  const source = String(text ?? '');
  let at = 0;
  const token = () => {
    for (;;) {
      while (at < source.length && /\s/.test(source[at])) at++;
      if (source.startsWith('//', at)) { while (at < source.length && source[at] !== '\n') at++; continue; }
      break;
    }
    if (at >= source.length) return null;
    const char = source[at];
    if (char === '{' || char === '}') { at++; return { brace: char }; }
    if (char === '"') {
      let value = '';
      at++;
      while (at < source.length && source[at] !== '"') {
        if (source[at] === '\\' && at + 1 < source.length) { const next = source[at + 1]; value += next === 'n' ? '\n' : next === 't' ? '\t' : next; at += 2; }
        else value += source[at++];
      }
      at++;
      return { value };
    }
    let value = '';
    while (at < source.length && !/[\s{}"]/.test(source[at])) value += source[at++];
    return { value };
  };
  const parseObject = closing => {
    const object = {};
    for (;;) {
      const key = token();
      if (!key) { if (closing) throw new Error('Unterminated VDF object.'); return object; }
      if (key.brace === '}') { if (!closing) throw new Error('Unexpected } in VDF.'); return object; }
      if (key.brace) throw new Error('Unexpected { in VDF.');
      const next = token();
      if (!next) throw new Error('VDF key without a value.');
      if (next.brace === '{') object[key.value] = parseObject(true);
      else if (next.brace) throw new Error('Unexpected } in VDF.');
      else object[key.value] = next.value;
    }
  };
  return parseObject(false);
}
// Steam treats keys case-insensitively.
export function vdfGet(object, key) {
  if (!object || typeof object !== 'object') return undefined;
  const found = Object.keys(object).find(name => name.toLowerCase() === String(key).toLowerCase());
  return found === undefined ? undefined : object[found];
}

// --- binary -----------------------------------------------------------------

export const BINARY = Object.freeze({ MAP: 0x00, STRING: 0x01, INT32: 0x02, FLOAT32: 0x03, POINTER: 0x04, COLOR: 0x06, UINT64: 0x07, END: 0x08, INT64: 0x0a });
const KNOWN = new Set(Object.values(BINARY));

function readCString(buffer, at) {
  const end = buffer.indexOf(0, at);
  if (end < 0) throw new Error('shortcuts.vdf is truncated (unterminated string).');
  const raw = buffer.subarray(at, end);
  const text = raw.toString('utf8');
  // Invalid UTF-8 is kept as bytes so writing it back changes nothing.
  return { value: Buffer.from(text, 'utf8').equals(raw) ? text : Buffer.from(raw), next: end + 1 };
}

// A node is { type, key, value }: maps hold an array of nodes, strings a
// string (or Buffer), int32/pointer/color a number, float32 its 4 raw bytes,
// uint64/int64 a BigInt.
export function parseBinaryVdf(buffer) {
  let at = 0;
  const parseMap = () => {
    const nodes = [];
    for (;;) {
      if (at >= buffer.length) throw new Error('shortcuts.vdf is truncated.');
      const type = buffer[at++];
      if (type === BINARY.END) return nodes;
      if (!KNOWN.has(type)) throw new Error(`shortcuts.vdf has an entry of unknown type 0x${type.toString(16)}; AXRB does not change it.`);
      const key = readCString(buffer, at); at = key.next;
      const need = n => { if (at + n > buffer.length) throw new Error('shortcuts.vdf is truncated.'); };
      let value;
      if (type === BINARY.MAP) value = parseMap();
      else if (type === BINARY.STRING) { const text = readCString(buffer, at); value = text.value; at = text.next; }
      else if (type === BINARY.INT32 || type === BINARY.POINTER || type === BINARY.COLOR) { need(4); value = buffer.readInt32LE(at); at += 4; }
      else if (type === BINARY.FLOAT32) { need(4); value = Buffer.from(buffer.subarray(at, at + 4)); at += 4; }
      else if (type === BINARY.UINT64) { need(8); value = buffer.readBigUInt64LE(at); at += 8; }
      else { need(8); value = buffer.readBigInt64LE(at); at += 8; }
      nodes.push({ type, key: key.value, value });
    }
  };
  const nodes = parseMap();
  return { nodes, trailer: Buffer.from(buffer.subarray(at)) };
}

export function serializeBinaryVdf({ nodes, trailer = Buffer.alloc(0) }) {
  const parts = [];
  const text = value => { const raw = Buffer.isBuffer(value) ? value : Buffer.from(String(value), 'utf8'); if (raw.includes(0)) throw new Error('VDF strings cannot contain NUL.'); parts.push(raw, Buffer.from([0])); };
  const writeMap = list => {
    for (const node of list) {
      if (!KNOWN.has(node.type) || node.type === BINARY.END) throw new Error(`Cannot write VDF type ${node.type}.`);
      parts.push(Buffer.from([node.type]));
      text(node.key);
      const bytes = n => Buffer.alloc(n);
      if (node.type === BINARY.MAP) writeMap(node.value);
      else if (node.type === BINARY.STRING) text(node.value);
      else if (node.type === BINARY.FLOAT32) { if (!Buffer.isBuffer(node.value) || node.value.length !== 4) throw new Error('Invalid VDF float.'); parts.push(node.value); }
      else if (node.type === BINARY.UINT64) { const b = bytes(8); b.writeBigUInt64LE(BigInt(node.value)); parts.push(b); }
      else if (node.type === BINARY.INT64) { const b = bytes(8); b.writeBigInt64LE(BigInt(node.value)); parts.push(b); }
      else { const b = bytes(4); b.writeInt32LE(node.value | 0); parts.push(b); }
    }
    parts.push(Buffer.from([BINARY.END]));
  };
  writeMap(nodes);
  parts.push(trailer);
  return Buffer.concat(parts);
}

// --- shortcuts ----------------------------------------------------------------

const keyOf = node => (Buffer.isBuffer(node.key) ? node.key.toString('latin1') : node.key).toLowerCase();
const find = (list, key) => list.find(node => keyOf(node) === key.toLowerCase());

// Steam's id for a non-Steam shortcut, and the game id steam://rungameid takes.
export function shortcutAppId(exe, appName) {
  return (crc32(Buffer.from(`${exe}${appName}`, 'utf8')) | 0x80000000) >>> 0;
}
export function shortcutGameId(appid) {
  return ((BigInt(appid >>> 0) << 32n) | 0x02000000n).toString();
}

export function emptyShortcuts() { return { nodes: [{ type: BINARY.MAP, key: 'shortcuts', value: [] }], trailer: Buffer.alloc(0) }; }

function shortcutList(vdf) {
  let root = find(vdf.nodes, 'shortcuts');
  if (!root) { root = { type: BINARY.MAP, key: 'shortcuts', value: [] }; vdf.nodes.push(root); }
  if (root.type !== BINARY.MAP) throw new Error('shortcuts.vdf has no shortcuts list.');
  return root.value;
}
export function readShortcut(entry) {
  const value = key => find(entry.value, key)?.value;
  const tags = find(entry.value, 'tags');
  return { appid: (value('appid') ?? 0) >>> 0, appName: value('AppName') ?? value('appname') ?? '', exe: value('Exe') ?? '',
    startDir: value('StartDir') ?? '', launchOptions: value('LaunchOptions') ?? '',
    tags: tags?.type === BINARY.MAP ? tags.value.map(tag => tag.value) : [] };
}
export function listShortcuts(vdf) {
  return shortcutList(vdf).filter(entry => entry.type === BINARY.MAP).map(readShortcut);
}

// Adds or updates the shortcut whose Exe is `exe` (or whose appid matches).
// Fields of an existing entry that are not given are left exactly as they are.
export function upsertShortcut(vdf, { appid, appName, exe, startDir, icon = '', launchOptions = '', tags = [] }) {
  const list = shortcutList(vdf);
  let entry = list.find(item => item.type === BINARY.MAP && (find(item.value, 'Exe')?.value === exe || (find(item.value, 'appid')?.value >>> 0) === appid));
  if (!entry) {
    entry = { type: BINARY.MAP, key: String(list.length), value: [] };
    list.push(entry);
  }
  const set = (key, type, value) => {
    const node = find(entry.value, key);
    if (node) { if (node.type !== type) throw new Error(`shortcuts.vdf field ${key} has an unexpected type.`); node.value = value; }
    else entry.value.push({ type, key, value });
  };
  const keep = (key, type, value) => { if (!find(entry.value, key)) entry.value.push({ type, key, value }); };
  set('appid', BINARY.INT32, appid | 0);
  set(find(entry.value, 'appname') && !find(entry.value, 'AppName') ? 'appname' : 'AppName', BINARY.STRING, appName);
  set('Exe', BINARY.STRING, exe);
  set('StartDir', BINARY.STRING, startDir);
  set('icon', BINARY.STRING, icon);
  keep('ShortcutPath', BINARY.STRING, '');
  set('LaunchOptions', BINARY.STRING, launchOptions);
  keep('IsHidden', BINARY.INT32, 0);
  keep('AllowDesktopConfig', BINARY.INT32, 1);
  keep('AllowOverlay', BINARY.INT32, 1);
  keep('OpenVR', BINARY.INT32, 0);
  keep('Devkit', BINARY.INT32, 0);
  keep('DevkitGameID', BINARY.STRING, '');
  keep('DevkitOverrideAppID', BINARY.INT32, 0);
  keep('LastPlayTime', BINARY.INT32, 0);
  keep('FlatpakAppID', BINARY.STRING, '');
  const tagNode = find(entry.value, 'tags');
  const existing = tagNode?.type === BINARY.MAP ? tagNode.value.map(tag => tag.value) : [];
  const merged = [...existing, ...tags.filter(tag => !existing.includes(tag))];
  if (tagNode) tagNode.value = merged.map((tag, index) => ({ type: BINARY.STRING, key: String(index), value: tag }));
  else entry.value.push({ type: BINARY.MAP, key: 'tags', value: merged.map((tag, index) => ({ type: BINARY.STRING, key: String(index), value: tag })) });
  return readShortcut(entry);
}

// Removes matching shortcuts and renumbers the rest, as Steam writes them.
export function removeShortcuts(vdf, predicate) {
  const list = shortcutList(vdf);
  const kept = list.filter(entry => entry.type !== BINARY.MAP || !predicate(readShortcut(entry)));
  const removed = list.length - kept.length;
  if (removed) {
    list.length = 0;
    kept.forEach((entry, index) => { entry.key = String(index); list.push(entry); });
  }
  return removed;
}
