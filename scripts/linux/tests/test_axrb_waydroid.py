"""axrb-waydroid against fake waydroid, adb, ip and host bridge commands (Linux).

python3 -m unittest discover -s scripts/linux/tests"""
import json
import os
import stat
import subprocess
import sys
import tarfile
import tempfile
import textwrap
import unittest
from pathlib import Path

SCRIPT = Path(__file__).resolve().parents[1] / 'axrb-waydroid'

FAKE_WAYDROID = '''#!/usr/bin/env python3
import sys, os
log = os.environ['FAKE_LOG']
open(log, 'a').write('waydroid ' + ' '.join(sys.argv[1:]) + '\\n')
if sys.argv[1:] == ['--version']: print('1.6.3')
elif sys.argv[1] == 'status':
    print('Session:\\tRUNNING\\nContainer:\\tRUNNING\\nVendor type:\\tMAINLINE\\nIP address:\\t192.168.240.112')
'''

FAKE_ADB = '''#!/usr/bin/env python3
import sys, os
log = os.environ['FAKE_LOG']
args = sys.argv[1:]
if args[:1] == ['-s']: args = args[2:]
open(log, 'a').write('adb ' + ' '.join(args) + '\\n')
state = os.environ['FAKE_STATE']
if args[0] == 'connect': print('connected')
elif args[0] == 'get-state': print('device')
elif args[0] in ('install', 'install-multiple'): print('Success')
elif args[0] == 'uninstall': print('Success')
elif args[0] == 'push': print('1 file pushed')
elif args[0] == 'logcat':
    import time; time.sleep(30)
elif args[0] == 'shell':
    command = ' '.join(args[1:])
    if 'sys.boot_completed' in command: print('1')
    elif 'ro.product.cpu.abilist' in command: print('x86_64,arm64-v8a')
    elif 'ro.dalvik.vm.native.bridge' in command: print('libberberis_arm64.so')
    elif 'ro.build.version.release' in command: print('16')
    elif command.startswith('nc '): print('open')
    elif command.startswith('pidof'):
        # Running for three polls, then the game exits.
        count = int(open(state).read() or 0) if os.path.exists(state) else 0
        open(state, 'w').write(str(count + 1))
        if count < 3: print('4242')
'''

FAKE_IP = '''#!/bin/sh
echo "5: waydroid0    inet 192.168.240.1/24 brd 192.168.240.255 scope global waydroid0"
'''

FAKE_HOST = '''#!/usr/bin/env python3
import sys, time, signal
signal.signal(signal.SIGTERM, lambda *a: sys.exit(0))
print('AXRB host for ' + sys.argv[4] + ' ' + ' '.join(sys.argv[5:]), flush=True)
print('AXRB TCP: listening on ' + sys.argv[-1] + ':38490', flush=True)
time.sleep(60)
'''


def executable(path, text):
    path.write_text(text)
    path.chmod(path.stat().st_mode | stat.S_IEXEC)


class AxrbWaydroidTest(unittest.TestCase):
    def setUp(self):
        self.temp = Path(tempfile.mkdtemp())
        bin_dir = self.temp / 'bin'
        bin_dir.mkdir()
        executable(bin_dir / 'waydroid', FAKE_WAYDROID)
        executable(bin_dir / 'adb', FAKE_ADB)
        executable(bin_dir / 'ip', FAKE_IP)
        executable(self.temp / 'axrb-host', FAKE_HOST)
        self.root = self.temp / 'waydroid-root'
        self.root.mkdir()
        (self.root / 'waydroid.cfg').write_text('[waydroid]\nsystem_ota = https://waydroid-atv.github.io/ota/a16-qpr2/system\n'
                                                'mount_overlays = False\n\n[properties]\npersist.waydroid.width = 1920\n')
        self.log = self.temp / 'calls.log'
        self.env = dict(os.environ, PATH=f'{bin_dir}:{os.environ["PATH"]}', AXRB_WAYDROID_ROOT=str(self.root),
                        FAKE_LOG=str(self.log), FAKE_STATE=str(self.temp / 'pidof'))

    def call(self, *args, timeout=60):
        result = subprocess.run([sys.executable, str(SCRIPT), *args], env=self.env, capture_output=True, text=True,
                                timeout=timeout)
        lines = result.stdout.strip().splitlines()
        self.assertTrue(lines, result.stderr)
        return json.loads(lines[-1]), result

    def bridge(self):
        stage = self.temp / 'bridge'
        (stage / 'system/lib64/arm64').mkdir(parents=True)
        (stage / 'system/lib64/libberberis_arm64.so').write_bytes(b'\x7fELF')
        (stage / 'system/lib64/arm64/libc.so').write_bytes(b'\x7fELF')
        manifest = {'properties': {'ro.dalvik.vm.native.bridge': 'libberberis_arm64.so',
                                   'ro.product.cpu.abilist': 'x86_64,arm64-v8a'},
                    'opaque': ['system/lib64/arm64'],
                    'files': ['system/lib64/libberberis_arm64.so', 'system/lib64/arm64/libc.so']}
        (stage / 'bridge.json').write_text(json.dumps(manifest))
        archive = self.temp / 'bridge.tar.gz'
        with tarfile.open(archive, 'w:gz') as output:
            output.add(stage / 'bridge.json', 'bridge.json')
            output.add(stage / 'system', 'system')
        return archive

    def test_status(self):
        result, _ = self.call('status')
        self.assertTrue(result['ok'])
        self.assertEqual(result['waydroid'], '1.6.3')
        self.assertTrue(result['supported'])
        self.assertTrue(result['android16'])
        self.assertEqual(result['gateway'], '192.168.240.1')
        self.assertEqual(result['ip'], '192.168.240.112')

    def test_setup_root_installs_overlay_and_properties(self):
        result, process = self.call('setup-root', '--bridge', str(self.bridge()), '--image', 'keep')
        self.assertTrue(result['ok'], process.stderr)
        self.assertTrue((self.root / 'overlay/system/lib64/libberberis_arm64.so').is_file())
        self.assertTrue((self.root / 'overlay/system/lib64/arm64/libc.so').is_file())
        config = (self.root / 'waydroid.cfg').read_text()
        self.assertIn('ro.dalvik.vm.native.bridge = libberberis_arm64.so', config)
        self.assertIn('persist.waydroid.width = 1920', config)
        self.assertIn('mount_overlays = True', config)
        self.assertIn('waydroid upgrade --offline', self.log.read_text())
        state = json.loads((self.root / 'axrb-bridge.json').read_text())
        self.assertEqual(len(state['files']), 2)
        result, _ = self.call('status')
        self.assertTrue(result['bridge_properties'])

    def test_install_pushes_obb_files(self):
        apk = self.temp / 'game.apk'
        apk.write_bytes(b'PK')
        obb = self.temp / 'obb'
        obb.mkdir()
        (obb / 'main.1.com.example.game.obb').write_bytes(b'data')
        result, process = self.call('install', '--package', 'com.example.game', '--apk', str(apk), '--obb-dir', str(obb))
        self.assertTrue(result['ok'], process.stderr)
        self.assertEqual(result['files'], 1)
        calls = self.log.read_text()
        self.assertIn('adb install -r -g', calls)
        self.assertIn('/sdcard/Android/obb/com.example.game/main.1.com.example.game.obb', calls)

    def test_run_ends_with_the_game(self):
        logs = self.temp / 'logs'
        result, process = self.call('run', '--package', 'com.example.game', '--activity', 'com.example.game/.Main',
                                    '--host', str(self.temp / 'axrb-host'), '--title', 'Example', '--log-dir', str(logs),
                                    timeout=120)
        self.assertTrue(result['ok'], process.stderr)
        self.assertEqual(result['reason'], 'game exited')
        calls = self.log.read_text()
        self.assertIn('setprop debug.axrb.bridge_host 192.168.240.1', calls)
        self.assertIn('am start -n com.example.game/.Main', calls)
        self.assertIn('am force-stop com.example.game', calls)
        self.assertIn('AXRB TCP: listening on 192.168.240.1:38490', (logs / 'host.log').read_text())

    def test_run_rejects_foreign_activity(self):
        result, _ = self.call('run', '--package', 'com.example.game', '--activity', 'com.other/.Main',
                              '--host', str(self.temp / 'axrb-host'), '--title', 'x')
        self.assertFalse(result['ok'])


if __name__ == '__main__':
    unittest.main()
