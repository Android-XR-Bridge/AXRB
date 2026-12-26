"""Builds the framework's resource package (package id 0x01): the themes,
styles, layouts, drawables and colors that applications reference as
@android:... and ?android:attr/..., written for this runtime and compiled with
aapt2.

Applications are compiled against the SDK's android.jar, so their binary XML
and resource tables contain the platform's PUBLIC resource ids (for example
android:attr/layout_width = 0x010100f4). This package must use exactly those
ids. Both the id list and the attribute declarations (formats, enum and flag
values) are derived at build time from the public resource table of the pinned
platform jar -- API metadata, not framework content:

  public-ids.txt   every PUBLIC resource name -> id (aapt2 --stable-ids)
  attrs_public.xml a <attr> declaration for every PUBLIC attribute
  ids_public.xml   an <item type="id"> for every PUBLIC id

Everything else (values, styles, layouts, drawables) is the hand-written source
under direct/framework/res.
"""

import hashlib
import pathlib
import re
import shutil
import subprocess

SOURCE = pathlib.Path(__file__).resolve().parent / "res"
FORMATS = {"reference", "string", "integer", "boolean", "color", "float", "dimension", "fraction"}
JAVA_KEYWORDS = set("""abstract assert boolean break byte case catch char class const continue default do double else
    enum extends final finally float for goto if implements import instanceof int interface long native new package private
    protected public return short static strictfp super switch synchronized this throw throws transient try void volatile
    while true false null""".split())


def public_api(dump, platform):
    """The lines of public-ids.txt and attrs_public.xml from `aapt2 dump resources`."""
    ids = []
    attrs = ['<?xml version="1.0" encoding="utf-8"?>', f"<!-- Generated from the public resource table of {platform} android.jar. -->",
             "<resources>"]
    # Newer platforms place some (flagged) resources in a second type chunk with
    # another type id (e.g. string/safety_protection_display_text = 0x01dc0005).
    # aapt2 supports one id per type, so only the first type id of a type is kept.
    type_ids = {}
    i = 0
    while i < len(dump):
        # STAGED_ID: the id it had in a preview of its platform; the first number is the final one.
        found = re.match(r"\s+resource (0x[0-9a-f]{8}) ([a-z-]+)/([^ ]+) PUBLIC(?: STAGED_ID=0x[0-9a-f]{8})?$", dump[i])
        i += 1
        if not found:
            continue
        number, kind, name = found.groups()
        if type_ids.setdefault(kind, number[4:6]) != number[4:6]:
            continue
        ids.append(f"android:{kind}/{name} = {number}")
        if kind != "attr" or i == len(dump):
            continue
        types = re.search(r"\(attr\) type=([a-z|]+)", dump[i])
        if not types:
            continue
        types = types.group(1).split("|")
        symbols = []
        i += 1
        while i < len(dump):
            symbol = re.match(r"\s+([A-Za-z0-9_]+)\(0x[0-9a-f]{8}\)=0x([0-9a-f]{8})$", dump[i])
            if not symbol:
                break
            symbols.append(symbol.groups())
            i += 1
        formats = "|".join(t for t in types if t in FORMATS)
        declaration = f'  <attr name="{name}"' + (f' format="{formats}"' if formats else "")
        if not symbols:
            attrs.append(declaration + " />")
            continue
        tag = "flag" if "flags" in types else "enum"
        attrs.append(declaration + ">")
        for symbol, digits in symbols:
            # aapt2 turns every enum/flag symbol into an id and R.java field; a symbol
            # named after a Java keyword (e.g. "default") cannot be one. Framework XML
            # written for this runtime uses numeric values for those.
            if symbol.lower() in JAVA_KEYWORDS:
                continue
            value = int(digits, 16)
            text = "0x" + digits if tag == "flag" else str(value - (1 << 32) if value >> 31 else value)
            attrs.append(f'    <{tag} name="{symbol}" value="{text}" />')
        attrs.append("  </attr>")
    attrs.append("</resources>")
    return ids, attrs


def write_lines(path, lines):
    path.write_text("\n".join(lines) + "\n", encoding="utf-8")


def build(aapt2, android_jar, out, gen):
    """Writes the package to `out`/arun-framework-res.apk, which it returns, and `gen`/android/R.java."""
    platform = android_jar.parent.name
    cache = out / f"public-api-{platform}"
    cache.mkdir(parents=True, exist_ok=True)
    gen.mkdir(parents=True, exist_ok=True)

    # Public ids and attribute declarations (cached per platform jar).
    ids_file, attrs_file, stamp = cache / "public-ids.txt", cache / "attrs_public.xml", cache / "jar.sha256"
    jar_hash = hashlib.sha256(android_jar.read_bytes()).hexdigest().upper() + " v4"
    if not (ids_file.is_file() and attrs_file.is_file() and stamp.is_file() and stamp.read_text(encoding="utf-8").strip() == jar_hash):
        dump = subprocess.run([str(aapt2), "dump", "resources", str(android_jar)], check=True, stdout=subprocess.PIPE).stdout
        ids, attrs = public_api(dump.decode("utf-8").splitlines(), platform)
        write_lines(ids_file, ids)
        write_lines(attrs_file, attrs)
        stamp.write_text(jar_hash, encoding="utf-8")
        print(f"public API of {platform}: {len(ids)} resources", flush=True)

    work = out / "fwres-obj"
    if work.exists():
        shutil.rmtree(work)
    compiled, values = work / "compiled", work / "gen-res" / "values"
    compiled.mkdir(parents=True)
    # The generated attribute declarations are compiled as if they were one more
    # values file of the source tree.
    values.mkdir(parents=True)
    shutil.copyfile(attrs_file, values / "attrs_public.xml")
    # Public ids (android.R.id.*) carry no value; declare every one of them.
    names = re.findall(r"^android:id/([A-Za-z0-9_]+) = ", ids_file.read_text(encoding="utf-8"), re.MULTILINE)
    write_lines(values / "ids_public.xml", ['<?xml version="1.0" encoding="utf-8"?>', "<resources>",
                                            *(f'  <item type="id" name="{n}" />' for n in names), "</resources>"])

    subprocess.run([str(aapt2), "compile", "--dir", str(SOURCE / "res"), "-o", str(work / "res.zip")], check=True)
    for name in ("attrs_public.xml", "ids_public.xml"):
        subprocess.run([str(aapt2), "compile", str(values / name), "-o", str(compiled)], check=True)
    apk = out / "arun-framework-res.apk"
    if (gen / "android").exists():
        shutil.rmtree(gen / "android")
    subprocess.run([str(aapt2), "link", "-x", "--no-auto-version", "--no-version-vectors", "--stable-ids", str(ids_file), "--manifest",
                    str(SOURCE / "AndroidManifest.xml"), "--java", str(gen), "-o", str(apk), str(work / "res.zip"),
                    *(str(f) for f in sorted(compiled.glob("*.flat")))], check=True)
    return apk
