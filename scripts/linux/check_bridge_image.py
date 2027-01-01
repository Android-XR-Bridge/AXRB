#!/usr/bin/env python3
"""Checks the Digitalis bridge archive against a Waydroid system image (run as
root on Linux; mounts the image read-only): every NEEDED library of the
bridge's x86_64 libraries exists in the image or the bridge, every undefined
symbol is defined by one of them, and reports a native bridge the image
already has.

check_bridge_image.py system.img digitalis-bridge.tar.gz"""
import json
import os
import re
import subprocess
import sys
import tarfile
import tempfile
from pathlib import Path


def readelf(path, *flags):
    return subprocess.run(['readelf', '-W', *flags, str(path)], capture_output=True, text=True).stdout


def needed(path):
    return re.findall(r'\(NEEDED\)\s+Shared library: \[([^\]]+)\]', readelf(path, '-d'))


def symbols(path):
    defined, undefined = set(), set()
    for line in readelf(path, '--dyn-syms').splitlines():
        # GNU IFUNC symbols (bionic's string functions) print as an OS-specific type.
        parts = line.replace('<OS specific>: 10', 'IFUNC').split()
        if len(parts) < 8 or not parts[0].endswith(':'):
            continue
        name = parts[7].split('@')[0]
        if parts[3] in ('FILE', 'SECTION') or not name:
            continue
        if parts[6] == 'UND':
            if parts[4] != 'WEAK':
                undefined.add(name)
        else:
            defined.add(name)
    return defined, undefined


def mount_apexes(directory, temp, mounts):
    """Libraries of the image's APEX payloads (bionic and the rest live there)."""
    import zipfile
    libraries = {}
    for package in sorted(directory.glob('*.*apex')):
        try:
            with zipfile.ZipFile(package) as archive:
                names = archive.namelist()
                if 'original_apex' in names:  # compressed APEX
                    inner = Path(temp) / (package.stem + '.inner.apex')
                    inner.write_bytes(archive.read('original_apex'))
                    archive = zipfile.ZipFile(inner)
                    names = archive.namelist()
                if 'apex_payload.img' not in names:
                    continue
                payload = Path(temp) / (package.stem + '.img')
                payload.write_bytes(archive.read('apex_payload.img'))
        except zipfile.BadZipFile:
            continue
        target = Path(temp) / ('apex-' + package.stem)
        target.mkdir()
        if subprocess.run(['mount', '-o', 'loop,ro', str(payload), str(target)], capture_output=True).returncode != 0:
            continue
        mounts.append(target)
        for lib in list(target.glob('lib64/*.so')) + list(target.glob('lib64/bionic/*.so')):
            libraries.setdefault(lib.name, lib)
    return libraries


def main():
    image, archive = sys.argv[1], sys.argv[2]
    mount = tempfile.mkdtemp()
    subprocess.run(['mount', '-o', 'loop,ro', image, mount], check=True)
    try:
        root = Path(mount)
        system = root / 'system' if (root / 'system/lib64').is_dir() else root
        props = (system / 'build.prop').read_text(errors='replace') if (system / 'build.prop').exists() else ''
        report = {'release': re.findall(r'ro.build.version.release=(.*)', props),
                  'sdk': re.findall(r'ro.build.version.sdk=(.*)', props),
                  'image_native_bridge': re.findall(r'ro.dalvik.vm.native.bridge=(.*)', props),
                  'image_abilist': re.findall(r'ro.(?:system.)?product.cpu.abilist=(.*)', props)}
        report['image_translators'] = sorted(p.name for p in (system / 'lib64').glob('*')
                                             if re.search(r'ndk_translation|houdini|berberis', p.name))
        report['image_has_arm64_guest_dir'] = (system / 'lib64/arm64').is_dir()
        mounts = []
        with tempfile.TemporaryDirectory() as temp:
          try:
            with tarfile.open(archive) as bundle:
                bundle.extractall(temp)
            bridge = Path(temp) / 'system/lib64'
            hosts = sorted(bridge.glob('libberberis_*.so'))
            available = {p.name: p for p in (system / 'lib64').glob('*.so') if p.exists()}
            apex_libs = mount_apexes(system / 'apex', temp, mounts)
            for p in hosts:
                available[p.name] = p
            missing_libs, missing_symbols = {}, {}
            export_cache = {}

            def exports(lib):
                path = available.get(lib) or apex_libs.get(lib)
                if not path:
                    return None
                if path not in export_cache:
                    export_cache[path] = symbols(path)[0]
                return export_cache[path]

            for lib in hosts:
                deps = needed(lib)
                defined = set()
                absent = []
                for dep in deps:
                    found = exports(dep)
                    if found is None:
                        absent.append(dep)
                    else:
                        defined |= found
                own, undefined = symbols(lib)
                unresolved = sorted(undefined - defined - own)
                if absent:
                    missing_libs[lib.name] = absent
                if unresolved:
                    missing_symbols[lib.name] = unresolved[:40]
            report['host_libraries'] = len(hosts)
            report['missing_libraries'] = missing_libs
            report['unresolved_symbols'] = missing_symbols
            report['apex_payloads_mounted'] = len(mounts)
          finally:
            for target in mounts:
                subprocess.run(['umount', str(target)])
        print(json.dumps(report, indent=2))
    finally:
        subprocess.run(['umount', mount])
        os.rmdir(mount)


if __name__ == '__main__':
    main()
