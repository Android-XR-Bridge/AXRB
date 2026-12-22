// Stand-in for scripts/linux/axrb-waydroid in tests/waydroid.test.mjs. It
// records each invocation and answers like the helper: progress on stderr,
// one JSON object on the last stdout line, exit code 1 on failure.
// FAKE_LOG: file receiving one JSON line per call ({ args, assets })
// FAKE_MODE: '' | 'fail' (ok:false) | 'nojson' (crash without a result) |
//            'gamefail' (run fails) | 'hostfail' (host bridge exits with 3)
// FAKE_STOP: file whose existence ends a pending `run`
// FAKE_STATUS: JSON merged into the status result
import fs from 'node:fs';

const args = process.argv.slice(2);
const command = args[0];
const option = name => { const index = args.indexOf(name); return index >= 0 ? args[index + 1] : undefined; };
const record = { args };
const assets = option('--assets');
if (assets) record.assets = fs.readFileSync(assets, 'utf8').split('\n').filter(Boolean).map(line => line.split('\t'));
fs.appendFileSync(process.env.FAKE_LOG, `${JSON.stringify(record)}\n`);
const mode = process.env.FAKE_MODE || '';
const finish = value => { console.log(JSON.stringify(value)); process.exit(value.ok ? 0 : 1); };
console.error(`${command}: starting`);
console.log('{ not the result');
if (mode === 'fail') finish({ ok: false, error: `${command} failed in the fake helper` });
if (mode === 'nojson') { console.error('Traceback (most recent call last): fake crash'); process.exit(1); }
if (command === 'status') {
  finish({ ok: true, waydroid: '1.6.3', supported: true, initialized: true, gateway: '192.168.240.1', gpus: [],
    system_ota: 'https://waydroid-atv.github.io/ota/a16-qpr2/system', android16: true, bridge_properties: true,
    bridge: { files: ['system/lib64/libberberis_arm64.so'] }, session: 'RUNNING', container: 'RUNNING', ip: '192.168.240.112',
    ...JSON.parse(process.env.FAKE_STATUS || '{}') });
} else if (command === 'run') {
  const stop = process.env.FAKE_STOP;
  const deadline = Date.now() + 20000;
  const timer = setInterval(() => {
    if ((stop && fs.existsSync(stop)) || Date.now() > deadline) {
      clearInterval(timer);
      if (mode === 'gamefail') finish({ ok: false, error: 'The host bridge did not start; is an OpenXR runtime with a headset running?' });
      if (mode === 'hostfail') finish({ ok: true, reason: 'host bridge exited', host_exit: 3, logs: '/tmp/axrb-logs' });
      finish({ ok: true, reason: fs.existsSync(stop) ? 'game exited' : 'timeout', host_exit: 0, logs: option('--log-dir') || '' });
    }
  }, 30);
} else if (command === 'stop') {
  if (process.env.FAKE_STOP) fs.writeFileSync(process.env.FAKE_STOP, 'stop');
  finish({ ok: true });
} else if (command === 'install') finish({ ok: true, package: option('--package'), files: record.assets?.length || 0 });
else finish({ ok: true });
