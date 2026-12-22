// APK identity without aapt2: reads the binary AndroidManifest.xml (AXML) and
// resources.arsc directly. The Steam Frame build is ARM64 and the bundled
// aapt2 is x86_64, so this replaces launcher/inspect_apk.py there; it returns
// the same fields (package, activity, split, versionCode, name, version,
// image, patched, nativeAbis) and follows the same activity rules.
import yauzl from 'yauzl';

const ANDROID_NS = 'http://schemas.android.com/apk/res/android';
// android:* attribute resource ids, for manifests whose attribute names are
// stripped from the string pool.
const ATTRIBUTE_IDS = { 0x01010001: 'label', 0x01010002: 'icon', 0x01010003: 'name', 0x0101000e: 'enabled',
  0x01010010: 'exported', 0x0101021b: 'versionCode', 0x0101021c: 'versionName' };
const TYPE = { NULL: 0x00, REFERENCE: 0x01, STRING: 0x03, FLOAT: 0x04, INT_DEC: 0x10, INT_HEX: 0x11, BOOLEAN: 0x12 };

function fail(message = 'APK does not contain a launchable Android application') { throw new Error(message); }

// ResStringPool: UTF-8 or UTF-16 strings, indexed.
export function readStringPool(buffer, start) {
  const headerSize = buffer.readUInt16LE(start + 2);
  const count = buffer.readUInt32LE(start + 8), flags = buffer.readUInt32LE(start + 16);
  const stringsStart = start + buffer.readUInt32LE(start + 20);
  const utf8 = (flags & 0x100) !== 0;
  const strings = new Array(count);
  for (let index = 0; index < count; index++) {
    let at = stringsStart + buffer.readUInt32LE(start + headerSize + index * 4);
    if (utf8) {
      // UTF-16 length, then UTF-8 byte length, each one or two bytes.
      at += (buffer[at] & 0x80) ? 2 : 1;
      let length = buffer[at];
      if (length & 0x80) { length = ((length & 0x7f) << 8) | buffer[at + 1]; at += 2; } else at += 1;
      strings[index] = buffer.toString('utf8', at, at + length);
    } else {
      let length = buffer.readUInt16LE(at);
      if (length & 0x8000) { length = ((length & 0x7fff) << 16) | buffer.readUInt16LE(at + 2); at += 4; } else at += 2;
      strings[index] = buffer.toString('utf16le', at, at + length * 2);
    }
  }
  return strings;
}

// Binary XML into a tree of { tag, attributes: { name: { type, data, string } }, children }.
export function parseAxml(buffer) {
  if (buffer.length < 8 || buffer.readUInt16LE(0) !== 0x0003) fail('AndroidManifest.xml is not binary XML.');
  let strings = [], resourceIds = [];
  const root = { tag: '#document', attributes: {}, children: [] }, stack = [root];
  let at = buffer.readUInt16LE(2);
  const end = Math.min(buffer.length, buffer.readUInt32LE(4));
  while (at + 8 <= end) {
    const type = buffer.readUInt16LE(at), headerSize = buffer.readUInt16LE(at + 2), size = buffer.readUInt32LE(at + 4);
    if (size < 8 || at + size > end) break;
    if (type === 0x0001) strings = readStringPool(buffer, at);
    else if (type === 0x0180) { resourceIds = []; for (let p = at + headerSize; p + 4 <= at + size; p += 4) resourceIds.push(buffer.readUInt32LE(p)); }
    else if (type === 0x0102) {
      const body = at + 16;
      const tag = strings[buffer.readUInt32LE(body + 4)] ?? '';
      const attributeStart = buffer.readUInt16LE(body + 8), attributeSize = buffer.readUInt16LE(body + 10), count = buffer.readUInt16LE(body + 12);
      const element = { tag, attributes: {}, children: [] };
      for (let index = 0; index < count; index++) {
        const a = body + attributeStart + index * attributeSize;
        const nsIndex = buffer.readUInt32LE(a), nameIndex = buffer.readUInt32LE(a + 4), raw = buffer.readUInt32LE(a + 8);
        const dataType = buffer[a + 15], data = buffer.readUInt32LE(a + 16);
        const namespace = nsIndex === 0xffffffff ? '' : strings[nsIndex] ?? '';
        // Prefer the resource id: obfuscated manifests rename or blank attributes.
        let name = ATTRIBUTE_IDS[resourceIds[nameIndex]] || strings[nameIndex] || '';
        if (ATTRIBUTE_IDS[resourceIds[nameIndex]] || namespace === ANDROID_NS) name = `android:${name}`;
        element.attributes[name] = { type: dataType, data, string: raw !== 0xffffffff ? strings[raw] : dataType === TYPE.STRING ? strings[data] : undefined };
      }
      stack.at(-1).children.push(element);
      stack.push(element);
    } else if (type === 0x0103) { if (stack.length > 1) stack.pop(); }
    at += size;
  }
  return root;
}

// resources.arsc: entries by resource id, each a list of { config, value }.
export function parseArsc(buffer) {
  if (buffer.length < 12 || buffer.readUInt16LE(0) !== 0x0002) fail('resources.arsc is not a resource table.');
  const table = { strings: [], entries: new Map() };
  let at = buffer.readUInt16LE(2);
  while (at + 8 <= buffer.length) {
    const type = buffer.readUInt16LE(at), size = buffer.readUInt32LE(at + 4);
    if (size < 8) break;
    if (type === 0x0001) table.strings = readStringPool(buffer, at);
    else if (type === 0x0200) parsePackage(buffer, at, size, table);
    at += size;
  }
  return table;
}
function parsePackage(buffer, start, size, table) {
  const packageId = buffer.readUInt32LE(start + 8);
  let at = start + buffer.readUInt16LE(start + 2);
  const end = start + size;
  while (at + 8 <= end) {
    const type = buffer.readUInt16LE(at), headerSize = buffer.readUInt16LE(at + 2), chunkSize = buffer.readUInt32LE(at + 4);
    if (chunkSize < 8) break;
    if (type === 0x0201) {
      const typeId = buffer[at + 8], flags = buffer[at + 9];
      const count = buffer.readUInt32LE(at + 12), entriesStart = at + buffer.readUInt32LE(at + 16);
      const configStart = at + 20, config = { density: buffer.readUInt16LE(configStart + 14),
        language: buffer.toString('latin1', configStart + 8, configStart + 10).replace(/\0/g, ''),
        country: buffer.toString('latin1', configStart + 10, configStart + 12).replace(/\0/g, '') };
      const sparse = (flags & 0x01) !== 0, offset16 = (flags & 0x02) !== 0;
      const offsets = [];
      for (let index = 0; index < count; index++) {
        if (sparse) offsets.push([buffer.readUInt16LE(at + headerSize + index * 4), buffer.readUInt16LE(at + headerSize + index * 4 + 2) * 4]);
        else if (offset16) { const value = buffer.readUInt16LE(at + headerSize + index * 2); if (value !== 0xffff) offsets.push([index, value * 4]); }
        else { const value = buffer.readUInt32LE(at + headerSize + index * 4); if (value !== 0xffffffff) offsets.push([index, value]); }
      }
      for (const [index, offset] of offsets) {
        const entry = entriesStart + offset;
        if (entry + 8 > at + chunkSize) continue;
        const entryFlags = buffer.readUInt16LE(entry + 2);
        if (entryFlags & 0x0001) continue; // complex (bag) entries carry no single value
        const value = entry + buffer.readUInt16LE(entry);
        const id = ((packageId & 0xff) << 24 | typeId << 16 | index) >>> 0;
        if (!table.entries.has(id)) table.entries.set(id, []);
        table.entries.get(id).push({ config, value: { type: buffer[value + 3], data: buffer.readUInt32LE(value + 4) } });
      }
    }
    at += chunkSize;
  }
}

// A typed value as text, following references through the table. pick
// chooses among configurations (default: the one without locale or density).
function resolve(value, table, pick = defaultConfig, depth = 0) {
  if (!value) return undefined;
  if (value.string !== undefined && value.type === TYPE.STRING) return value.string;
  if (value.type === TYPE.REFERENCE) {
    if (depth > 8 || !table) return undefined;
    const candidates = table.entries.get(value.data);
    if (!candidates?.length) return undefined;
    return resolve(pick(candidates).value, table, pick, depth + 1);
  }
  if (value.type === TYPE.STRING) return value.string ?? table?.strings[value.data];
  if (value.type === TYPE.INT_DEC || value.type === TYPE.INT_HEX) return String(value.type === TYPE.INT_DEC ? value.data | 0 : value.data);
  if (value.type === TYPE.BOOLEAN) return value.data !== 0 ? 'true' : 'false';
  return value.string;
}
function defaultConfig(candidates) {
  return candidates.find(c => !c.config.language && !c.config.country && !c.config.density)
    || candidates.find(c => !c.config.language && !c.config.country) || candidates[0];
}

const attribute = (element, name) => element.attributes[name];
const isFalse = value => value && ((value.type === TYPE.BOOLEAN && value.data === 0) || value.string === 'false');

function qualified(packageName, name) {
  return name.startsWith('.') ? packageName + name : name.includes('.') ? name : `${packageName}.${name}`;
}

// aapt2's launchable-activity (MAIN + LAUNCHER), else inspect_apk.py's
// fallback: an enabled, exported MAIN entry with INFO, LAUNCHER or the Quest
// VR category, in that order.
export function launchActivity(manifest, packageName, table) {
  const application = manifest.children.find(c => c.tag === 'manifest')?.children.find(c => c.tag === 'application');
  if (!application) return '';
  const components = application.children.filter(c => c.tag === 'activity' || c.tag === 'activity-alias');
  const filters = component => component.children.filter(c => c.tag === 'intent-filter').map(filter => ({
    actions: new Set(filter.children.filter(c => c.tag === 'action').map(c => resolve(attribute(c, 'android:name'), table))),
    categories: new Set(filter.children.filter(c => c.tag === 'category').map(c => resolve(attribute(c, 'android:name'), table))),
  }));
  const name = component => resolve(attribute(component, 'android:name'), table) || '';
  const matches = (component, category) => filters(component).some(f => f.actions.has('android.intent.action.MAIN') && f.categories.has(category));
  const launcher = components.find(c => name(c) && matches(c, 'android.intent.category.LAUNCHER'));
  if (launcher) return qualified(packageName, name(launcher));
  if (isFalse(attribute(application, 'android:enabled'))) return '';
  for (const category of ['android.intent.category.INFO', 'android.intent.category.LAUNCHER', 'com.oculus.intent.category.VR']) {
    for (const component of components) {
      if (isFalse(attribute(component, 'android:enabled')) || isFalse(attribute(component, 'android:exported')) || !name(component)) continue;
      if (matches(component, category)) return qualified(packageName, name(component));
    }
  }
  return '';
}

function openZip(file) {
  return new Promise((resolve, reject) => yauzl.open(file, { lazyEntries: true, autoClose: false }, (error, zip) => error ? reject(error) : resolve(zip)));
}
async function listEntries(zip) {
  const entries = new Map();
  await new Promise((resolve, reject) => {
    zip.on('entry', entry => { entries.set(entry.fileName, entry); zip.readEntry(); });
    zip.on('end', resolve); zip.on('error', reject);
    zip.readEntry();
  });
  return entries;
}
async function readEntry(zip, entry, limit = 64 * 1024 * 1024) {
  if (entry.uncompressedSize > limit) fail(`${entry.fileName} is too large to read.`);
  const stream = await new Promise((resolve, reject) => zip.openReadStream(entry, (error, value) => error ? reject(error) : resolve(value)));
  const chunks = [];
  for await (const chunk of stream) chunks.push(chunk);
  return Buffer.concat(chunks);
}

export async function inspectApk(file, { allowSplit = false } = {}) {
  const zip = await openZip(file);
  try {
    const entries = await listEntries(zip);
    const manifestEntry = entries.get('AndroidManifest.xml');
    if (!manifestEntry) fail();
    const manifest = parseAxml(await readEntry(zip, manifestEntry));
    const arscEntry = entries.get('resources.arsc');
    const table = arscEntry ? parseArsc(await readEntry(zip, arscEntry, 256 * 1024 * 1024)) : null;
    const root = manifest.children.find(c => c.tag === 'manifest');
    if (!root) fail();
    const packageName = resolve(attribute(root, 'package'), table) || '';
    const split = resolve(attribute(root, 'split'), table) || '';
    const activity = packageName && !split ? launchActivity(manifest, packageName, table) : '';
    if (!packageName || (!activity && !(allowSplit && split))) fail();
    const application = root.children.find(c => c.tag === 'application');
    const label = application ? resolve(attribute(application, 'android:label'), table) : undefined;
    const names = [...entries.keys()];
    const result = {
      package: packageName, activity: activity ? `${packageName}/${activity}` : '', split,
      versionCode: resolve(attribute(root, 'android:versionCode'), table) || '',
      name: label || packageName, version: resolve(attribute(root, 'android:versionName'), table) || '', image: '',
      patched: names.some(name => /overport|ovrport/i.test(name)),
      nativeAbis: [...new Set(names.filter(n => n.startsWith('lib/') && n.endsWith('.so')).map(n => n.split('/')[1]))].sort(),
    };
    // The densest PNG launcher icon below 2 MB, as inspect_apk.py picks it.
    const icon = application && attribute(application, 'android:icon');
    if (icon?.type === TYPE.REFERENCE && table) {
      const candidates = [...(table.entries.get(icon.data) || [])].sort((a, b) => a.config.density - b.config.density);
      for (const candidate of candidates.reverse()) {
        const target = resolve(candidate.value, table, items => items.at(-1));
        const entry = target && entries.get(target);
        if (entry && target.endsWith('.png') && entry.uncompressedSize < 2 * 1024 * 1024) {
          result.image = `data:image/png;base64,${(await readEntry(zip, entry)).toString('base64')}`;
          break;
        }
      }
    }
    return result;
  } finally { zip.close(); }
}
