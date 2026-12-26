import { useEffect, useRef, useState } from 'react';
import { ChevronDown, RefreshCw } from 'lucide-react';
import { Button } from '@/components/ui/button';
import { Input } from '@/components/ui/input';
import { activeStatuses, bytes, call, EmulatorStatus } from './common';
import { AngleChoice, FrameFacts, HleFacts, WaydroidFacts, WaydroidResourceWarning } from './setup';

// Steam Frame: Lepton, Steam and the bundled Java, the Steam account that
// gets the shortcuts, and a Steam restart to show new shortcuts.
function FrameSettings({ state, run, pending, notify }) {
  const refresh = () => run('frame-status', () => call('frameStatus'));
  useEffect(() => { void refresh(); }, []);
  const frame = state.setup?.frame;
  return <div className="space-y-3 border-b pb-4" data-frame-settings>
    <div className="flex items-center justify-between gap-4">
      <div>Steam Frame</div>
      <div className="flex shrink-0 gap-2">
        <Button type="button" variant="outline" size="sm" disabled={pending.has('frame-status')} onClick={refresh}><RefreshCw className={pending.has('frame-status') ? 'animate-spin' : ''} />Refresh</Button>
        {frame && !frame.lepton?.installed && <Button type="button" variant="outline" size="sm" onClick={() => run('frame-lepton', () => call('frameInstallLepton'))}>Install Lepton</Button>}
        <Button type="button" variant="outline" size="sm" disabled={pending.has('frame-restart') || Boolean(state.running) || !frame?.steamRunning}
          onClick={() => run('frame-restart', async () => { await call('frameRestartSteam'); notify('Steam is restarting'); })}>Restart Steam</Button>
      </div>
    </div>
    <FrameFacts frame={frame} />
    {frame?.accounts?.length > 1 && <div className="space-y-2">
      <label htmlFor="frame-account">Steam account for game shortcuts</label>
      <select id="frame-account" className="w-full rounded-md border bg-background p-2" value={frame.account}
        onChange={e => { const account = e.target.value; run('frame-account', () => call('frameAccount', account)); }}>
        {frame.accounts.map(account => <option key={account.id} value={account.id}>{account.name}{account.mostRecent ? ' (signed in last)' : ''}</option>)}
      </select>
    </div>}
    <p className="text-xs text-muted-foreground">Install patches each game with OVRPort (run by the bundled Java), copies it to {frame?.installRoot || '~/Applications/axrb-frame'} for Lepton and adds it to your Steam library. Steam shows new shortcuts after it restarts.</p>
  </div>;
}

// Linux: Waydroid's state, refreshed on request, and setup again with the
// installed image kept (after a Waydroid update or reset of its overlay).
function WaydroidSettings({ state, run, pending, notify }) {
  const refresh = () => run('waydroid-status', () => call('waydroidStatus'));
  useEffect(() => { void refresh(); }, []);
  const waydroid = state.setup?.waydroid;
  return <div className="space-y-3 border-b pb-4" data-waydroid-settings>
    <div className="flex items-center justify-between gap-4">
      <div>Waydroid</div>
      <div className="flex shrink-0 gap-2">
        <Button type="button" variant="outline" size="sm" disabled={pending.has('waydroid-status')} onClick={refresh}><RefreshCw className={pending.has('waydroid-status') ? 'animate-spin' : ''} />Refresh</Button>
        <Button type="button" variant="outline" size="sm" disabled={pending.has('waydroid-setup') || state.busy || Boolean(state.running) || waydroid?.initialized === false}
          onClick={() => run('waydroid-setup', async () => { await call('waydroidSetup', { image: 'keep' }); notify('Reinstalling the bridge and runtime'); })}>Reinstall bridge and runtime</Button>
      </div>
    </div>
    <WaydroidFacts waydroid={waydroid} />
    <WaydroidResourceWarning waydroid={waydroid} />
    <p className="break-all text-xs text-muted-foreground">Runtime data: {state.setup?.directory || state.settings.managedDirectory}</p>
    <p className="text-xs text-muted-foreground">Games are installed into Waydroid and keep their Android data there. Reinstalling keeps the Android image, its apps and saves.</p>
  </div>;
}

// macOS and Windows: what the HLE runtime needs and where it was found, checked
// again on request. Windows can add OpenGL ES support here when setup left it out.
function HleSettings({ state, run, pending }) {
  const [accepted, setAccepted] = useState(false);
  const hle = state.setup?.hle, windows = state.platform === 'windows';
  return <div className={windows ? 'space-y-3' : 'space-y-3 border-b pb-4'} data-hle-settings>
    <div className="flex items-center justify-between gap-4">
      <div>HLE runtime</div>
      <Button type="button" variant="outline" size="sm" disabled={pending.has('hle-check')} onClick={() => run('hle-check', () => call('setupCheck'))}><RefreshCw className={pending.has('hle-check') ? 'animate-spin' : ''} />Check again</Button>
    </div>
    <HleFacts hle={hle} />
    {windows && hle?.checks.some(check => check.id === 'angle' && !check.ok) && <div className="space-y-2">
      <AngleChoice accepted={accepted} setAccepted={setAccepted} />
      <Button type="button" variant="outline" size="sm" disabled={!accepted || pending.has('hle-angle') || state.busy || Boolean(state.running)}
        onClick={() => run('hle-angle', () => call('setupStart', { accepted: true }))}>Download</Button>
    </div>}
    {windows ? <p className="break-words text-xs text-muted-foreground" data-hle-containers>Installed games and their saves are in {hle?.containers || 'the runtime data folder'}. VR games use the PC's active OpenXR runtime.</p> : <><p className="text-xs text-muted-foreground">Games are installed into containers in {hle?.containers || '~/Library/Application Support/AXRB/containers'} and keep their saves there. VR games stream to your headset through RinCast's streamer on this Mac.</p>
    <label className="flex items-center justify-between gap-4" htmlFor="gameplay-window">
      <span>Gameplay window<span className="block text-xs text-muted-foreground">Shows what the headset shows in a window on this Mac. Closing it ends the game. Applies on the next game launch.</span></span>
      <input id="gameplay-window" type="checkbox" role="switch" checked={state.settings.gameplayWindow !== false} disabled={pending.has('gameplayWindow')}
        className="size-4 accent-primary" onChange={e => { const enabled = e.target.checked; run('gameplayWindow', () => call('gameplayWindow', enabled)); }} />
    </label></>}
  </div>;
}

export function Settings({ state, run, pending, notify }) {
  // The Linux build runs games in Waydroid: the direct-mode options below do not apply.
  // macOS and Windows run games in the HLE runtime: the direct-mode options do not apply there either.
  const windows = state.platform === 'windows', linux = windows || ['linux', 'frame', 'macos'].includes(state.platform);
  const [draft, setDraft] = useState({ ...state.settings });
  const [dirty, setDirty] = useState(false);
  const [report, setReport] = useState(null);
  const [scan, setScan] = useState(null);
  const [debloatProgress, setDebloatProgress] = useState(null);
  const [debloatResult, setDebloatResult] = useState(null);
  useEffect(() => window.axrb.onDebloatProgress(setDebloatProgress), []);
  const debloat = restore => run('debloat', async () => {
    setDebloatProgress(null); setDebloatResult(null);
    const result = await call('debloat', restore);
    if (result) {
      setDebloatResult(result);
      notify(`${result.completed - result.failures.length} Android apps ${restore ? 'restored' : 'removed'}${result.failures.length ? `; ${result.failures.length} failed` : ''}`);
    }
  });
  const [storage, setStorage] = useState(state.settings.storageGB ?? 32);
  const [storageInfo, setStorageInfo] = useState(null);
  const [storageError, setStorageError] = useState('');
  const [loadingStorage, setLoadingStorage] = useState(false);
  const storageRequest = useRef(false);
  const hostCapacity = storageInfo?.host.totalBytes || 0;
  const hostEnvironment = Math.min(storageInfo?.host.usedBytes || 0, hostCapacity);
  const hostUsed = Math.max(0, Math.min(hostCapacity, hostCapacity - (storageInfo?.host.freeBytes || 0)));
  const hostOther = Math.min(Math.max(0, hostUsed - hostEnvironment), hostCapacity - hostEnvironment);
  const hostFree = Math.max(0, hostCapacity - hostEnvironment - hostOther);
  const hostPercent = value => hostCapacity ? `${value / hostCapacity * 100}%` : '0%';
  const androidPercent = value => storageInfo?.android?.totalBytes
    ? `${Math.min(100, value / storageInfo.android.totalBytes * 100)}%` : '0%';
  const edit = (key, value) => { setDraft(d => ({ ...d, [key]: value })); setDirty(true); };
  const refreshStorageInfo = async () => {
    if (storageRequest.current) return;
    storageRequest.current = true; setLoadingStorage(true); setStorageError('');
    try { setStorageInfo(await call('storageInfo')); }
    catch (error) { setStorageError(error.message); }
    finally { storageRequest.current = false; setLoadingStorage(false); }
  };
  useEffect(() => {
    void refreshStorageInfo();
    const timer = setInterval(() => void refreshStorageInfo(), 30000);
    return () => clearInterval(timer);
  }, []);
  const browse = key => run(`choose-${key}`, async () => {
    const value = await call(key === 'ovrportCli' ? 'chooseCli' : 'chooseFolder');
    if (value) edit(key, value);
  });
  const field = (key, label, options = {}) => <div className="space-y-2">
    <label htmlFor={key}>{label}</label>
    <div className="flex gap-2"><Input id={key} name={key} value={draft[key] ?? ''} onChange={e => edit(key, e.target.value)} {...options} />
      {['downloadDir', 'ovrportCli'].includes(key) && <Button type="button" variant="outline" disabled={pending.has(`choose-${key}`)} onClick={() => browse(key)}>Browse</Button>}
    </div>
  </div>;
  return <form id="settings-form" className="max-w-2xl space-y-7" onSubmit={e => {
    e.preventDefault(); run('settings', async () => {
      await call('settings', { ...draft, port: Number(draft.port), memoryMB: Number(draft.memoryMB), cpuCores: Number(draft.cpuCores ?? 4) });
      setDirty(false); notify('Saved');
    });
  }}>
    {field('downloadDir', 'Download folder', { required: true })}
    {!linux && <div className="space-y-2">
      <label htmlFor="directTranslator">ARM64 translator</label>
      <select id="directTranslator" className="w-full rounded-md border bg-background p-2"
        value={draft.directTranslator ?? 'dynarmic'} onChange={e => edit('directTranslator', e.target.value)}>
        <option value="dynarmic">Dynarmic (default)</option>
        <option value="digitalis">Digitalis (experimental)</option>
      </select>
      <p className="text-xs text-muted-foreground">Used for direct mode on the next game launch. Try Digitalis if a game encounters unsupported ARM instructions.</p>
    </div>}
    {!windows && field('ovrportCli', 'ovrport CLI', { placeholder: 'Optional .exe or .jar' })}
    {state.portable && windows && <p className="text-sm text-muted-foreground">Portable mode keeps downloads, imported files, installed games and their saves inside its folder.</p>}
    {state.portable && !windows && <p className="text-sm text-muted-foreground">Portable mode keeps downloads, imported files and patch output inside its folder. Put the complete optional ovrport CLI distribution inside that folder before selecting it. Java, when required by the CLI, remains a system prerequisite.</p>}
    <div className="flex items-center justify-between border-y py-4"><span>Meta{state.signedIn && <span className="ml-3 text-muted-foreground">Connected</span>}</span>
      <Button type="button" variant="outline" disabled={pending.has('account')} onClick={() => run('account', () => call(state.signedIn ? 'logout' : 'login'))}>{state.signedIn ? 'Sign out' : 'Connect'}</Button>
    </div>
    {state.portable && <p className="text-sm text-muted-foreground">This portable install stores your Meta session unencrypted in data/meta-session.txt inside its folder. Anyone with a copy can use your Meta session for the store and downloads until it expires. Sign out before sharing or discarding the folder. Signing out does not revoke earlier copies; revoke the session in Meta account settings if the folder or drive is lost.</p>}
    {state.platform === 'frame' ? <FrameSettings state={state} run={run} pending={pending} notify={notify} /> : ['macos', 'windows'].includes(state.platform) ? <HleSettings state={state} run={run} pending={pending} /> : linux ? <WaydroidSettings state={state} run={run} pending={pending} notify={notify} /> : state.build?.emulatorEnabled === false ? <div className="space-y-2 border-b pb-4" data-emulatorless><div>Direct Android storage</div><p className="break-all text-sm text-muted-foreground">{state.setup?.directory || state.settings.managedDirectory}</p><p className="text-sm text-muted-foreground">Game files and saves are stored directly on Windows. The Android Emulator backend is disabled in this build.</p></div> : state.setup?.directOnly ? <div className="flex items-center justify-between gap-4 border-b pb-4" data-direct-only>
      <div className="space-y-1"><div>Android emulator</div><p className="text-sm text-muted-foreground">Not set up. Games play in direct mode, without the emulator.</p></div>
      <Button type="button" variant="outline" disabled={pending.has('setup-resume') || state.busy || Boolean(state.running)}
        onClick={() => run('setup-resume', () => call('setupResume'))}>Set up Android emulator</Button>
    </div> : <details className="group" data-runtime-settings><summary className="flex cursor-pointer list-none items-center justify-between py-1">Android runtime<ChevronDown className="size-4 transition-transform group-open:rotate-180" /></summary>
      <div className="mt-5 space-y-5">
        <div className="flex items-center justify-between gap-4 rounded-md border p-3">
          <EmulatorStatus emulator={state.emulator} />
          <div className="flex shrink-0 gap-2">
            <Button type="button" variant="outline" disabled={pending.has('start-android') || state.busy || ['online', 'starting'].includes(state.emulator?.phase)}
              onClick={() => run('start-android', async () => { await call('startAndroid'); await refreshStorageInfo(); notify('Android started'); })}>Start</Button>
            <Button type="button" variant="outline" disabled={pending.has('stop-android') || state.busy || Boolean(state.running) || !['online', 'starting'].includes(state.emulator?.phase)}
              onClick={() => run('stop-android', async () => { await call('stopAndroid'); await refreshStorageInfo(); notify('Android stopped'); })}>Stop</Button>
          </div>
        </div>
        {/* Escaped so the class stays valid under the stricter v-mode regex engine some Chromium builds use for pattern validation; an unescaped trailing hyphen used to pass unnoticed. */}
        <div className="space-y-2 rounded-md border p-3">
          <div className="flex items-center justify-between gap-3">
            <span>Debloat Android</span>
            <div className="flex gap-2">
              <Button type="button" variant="outline" disabled={state.busy || Boolean(state.running) || pending.has('debloat')} onClick={() => debloat(false)}>Remove optional apps</Button>
              <Button type="button" variant="outline" disabled={state.busy || Boolean(state.running) || pending.has('debloat')} onClick={() => debloat(true)}>Restore</Button>
            </div>
          </div>
          <p className="text-xs text-muted-foreground">Removes optional apps and Google Play services from Android. Games requiring Google services may need Restore. Keeps app data; does not shrink the system image.</p>
          {pending.has('debloat') && <div role="status" className="text-xs break-all">
            {debloatProgress ? <><progress className="w-full" max={debloatProgress.total || 1} value={debloatProgress.completed} />{debloatProgress.completed}/{debloatProgress.total} {debloatProgress.package}</> : 'Preparing Android…'}
          </div>}
          {debloatResult?.failures.length > 0 && <div role="alert" className="text-xs text-destructive">{debloatResult.failures.map(f => <p key={f.package}>{f.package}: {f.error}</p>)}</div>}
        </div>
        {!state.settings.managedDirectory && <>{field('sdk', 'Android SDK', { required: true })}{field('avd', 'Virtual device', { required: true, pattern: '[a-zA-Z0-9_\\-]+' })}</>}
        <div className="grid grid-cols-2 gap-4">{field('port', 'Port', { type: 'number', min: 5554, max: 5682, step: 2, required: true })}{field('memoryMB', 'Memory (MB)', { type: 'number', min: 2048, max: 16384, step: 1024, required: true })}</div>
        <div className="space-y-2">
          <label htmlFor="storageGB">Android storage (GB)</label>
          <div className="flex gap-2">
            <Input id="storageGB" name="storageGB" type="number" min="8" max="256" step="8"
              value={storage} onChange={e => setStorage(Number(e.target.value))} />
            <Button type="button" variant="outline" disabled={pending.has('storage') || storage === (state.settings.storageGB ?? 32)}
              onClick={() => run('storage', async () => {
                const result = await call('storage', Number(storage));
                await refreshStorageInfo();
                notify(result.changed ? `Android storage set to ${result.storageGB} GB. It grows on the next Android start.` : 'Android storage is already that size.');
              })}>Resize</Button>
          </div>
          <p className="text-xs text-muted-foreground">Storage can only grow, and only while Android is stopped. The space is claimed as Android fills it, not up front.</p>
        </div>
        <section className="space-y-3 rounded-md border p-4" aria-label="Storage usage" aria-live="polite">
          <div className="flex items-center justify-between gap-3">
            <h3 className="font-medium">Storage usage</h3>
            <Button type="button" variant="outline" size="sm" disabled={loadingStorage} onClick={() => void refreshStorageInfo()}>
              <RefreshCw className={loadingStorage ? 'animate-spin' : ''} />Refresh
            </Button>
          </div>
          {storageError && <p className="text-sm text-destructive">{storageError}</p>}
          {storageInfo && <>
            <div className="space-y-2">
              <div className="flex h-4 w-full overflow-hidden rounded-sm border bg-background" role="img"
                aria-label={`${storageInfo.host.drive} drive, ${bytes(storageInfo.host.totalBytes)} total: Android environment ${bytes(storageInfo.host.usedBytes)}, other data ${bytes(hostOther)}, free ${bytes(storageInfo.host.freeBytes)}`}>
                <span className="h-full bg-muted-foreground/50" style={{ width: hostPercent(hostOther) }} title={`Other drive usage: ${bytes(hostOther)}`} />
                <span className="h-full bg-primary" style={{ width: hostPercent(hostEnvironment) }} title={`Android environment: ${bytes(hostEnvironment)}`} />
                <span className="h-full" style={{ width: hostPercent(hostFree) }} title={`Free space: ${bytes(hostFree)}`} />
              </div>
              <div className="flex flex-wrap gap-x-5 gap-y-1 text-xs text-muted-foreground">
                <span className="flex items-center gap-1.5"><span className="size-2.5 rounded-sm bg-muted-foreground/50" />Other drive usage · {bytes(hostOther)}</span>
                <span className="flex items-center gap-1.5"><span className="size-2.5 rounded-sm bg-primary" />Android environment · {bytes(hostEnvironment)}</span>
                <span className="flex items-center gap-1.5"><span className="size-2.5 rounded-sm border" />Free · {bytes(hostFree)}</span>
                <span className="ml-auto">{storageInfo.host.drive} · {bytes(storageInfo.host.totalBytes)} total</span>
              </div>
            </div>
            {storageInfo.android
              ? <div className="space-y-2">
                <div className="flex items-baseline justify-between gap-3 text-sm">
                  <span>Android internal storage</span>
                  <span className="text-right tabular-nums text-muted-foreground">{bytes(storageInfo.android.usedBytes)} used · {bytes(storageInfo.android.freeBytes)} free of {bytes(storageInfo.android.totalBytes)}</span>
                </div>
                <div className="h-3 w-full overflow-hidden rounded-sm border bg-background" role="img"
                  aria-label={`Android internal storage: ${bytes(storageInfo.android.usedBytes)} used, ${bytes(storageInfo.android.freeBytes)} free, ${bytes(storageInfo.android.totalBytes)} total`}>
                  <div className="h-full bg-primary" style={{ width: androidPercent(storageInfo.android.usedBytes) }} />
                </div>
              </div>
              : <p className="text-xs text-muted-foreground">Start Android to see internal storage usage. Host usage is the allocated size of the managed runtime folder, or the AVD folder for a custom SDK setup. Values refresh every 30 seconds.</p>}
          </>}
          {!storageInfo && !storageError && <p className="text-sm text-muted-foreground">Loading storage usage…</p>}
        </section>
        <div className="space-y-2">
          <div className="flex items-center justify-between"><label htmlFor="cpuCores">vCPUs</label><output htmlFor="cpuCores">{draft.cpuCores ?? 4}</output></div>
          <input id="cpuCores" name="cpuCores" type="range" min="2" max="6" step="1" value={draft.cpuCores ?? 4} onChange={e => edit('cpuCores', Number(e.target.value))} className="w-full accent-primary" aria-describedby="cpu-restart" />
          <p id="cpu-restart" className="text-xs text-muted-foreground">Applies after restarting Android. Six is the emulator's own maximum. Leave some of the PC's cores free: past that, Android competes with the headset compositor and frames get worse, not better.</p>
        </div>
      </div>
    </details>}
    {!linux && <><div className="flex items-center justify-between gap-4">
      <div>
        <label htmlFor="precompose-projection-layers">Precompose projection layers</label>
        <p id="precompose-projection-layers-help" className="text-xs text-muted-foreground">Off by default. Enable for compatibility with games such as The Climb 2 that use multiple projection layers. This adds GPU cost and applies on the next game launch.</p>
      </div>
      <input id="precompose-projection-layers" type="checkbox" role="switch" checked={draft.precomposeProjectionLayers === true}
        className="size-4 shrink-0 accent-primary" aria-describedby="precompose-projection-layers-help"
        onChange={e => edit('precomposeProjectionLayers', e.target.checked)} />
    </div>
    <div className="flex items-center justify-between gap-4">
      <div>
        <label htmlFor="direct-gles">OpenGL ES games</label>
        <p id="direct-gles-help" className="text-xs text-muted-foreground">On by default. Direct mode runs OpenGL ES through ANGLE on Vulkan. Games that offer Vulkan as well may pick OpenGL ES, as on a Quest; turn this off to keep them on Vulkan. Applies on the next game launch.</p>
      </div>
      <input id="direct-gles" type="checkbox" role="switch" checked={draft.directGles !== false}
        className="size-4 shrink-0 accent-primary" aria-describedby="direct-gles-help"
        onChange={e => edit('directGles', e.target.checked)} />
    </div>
    <div className="space-y-2">
      <label htmlFor="texture-mode">Texture conversion</label>
      <select id="texture-mode" className="w-full rounded-md border bg-background px-3 py-2" value={draft.textureMode ?? 'gpu'}
        aria-describedby="texture-mode-help" onChange={e => edit('textureMode', e.target.value)}>
        <option value="gpu">Performance (GPU / BC3)</option>
        <option value="bc7">Higher quality (BC7)</option>
      </select>
      <p id="texture-mode-help" className="text-xs text-muted-foreground">Performance is the default. BC7 preserves more texture detail. Applies on the next game launch.</p>
    </div>
    <label className="flex items-center justify-between gap-4" htmlFor="fps-hud">
      <span>Show FPS in headset <span className="text-xs text-muted-foreground">(debug)</span></span>
      <input id="fps-hud" type="checkbox" role="switch" checked={state.settings.fpsHud === true} disabled={pending.has('fpsHud')}
        className="size-4 accent-primary" onChange={e => { const enabled = e.target.checked; run('fpsHud', () => call('fpsHud', enabled)); }} />
    </label></>}
    {/* A scan samples a session that is running, so there is nothing to offer
        between games and the control stays out of the way until there is. */}
    {state.running && !linux && <div className="space-y-3 border-t pt-5">
      <div className="flex items-center justify-between gap-4">
        <div>
          <div>Performance scan</div>
          <p className="text-xs text-muted-foreground">Watches the running game for ten seconds — Windows processes, GPU engines, Android threads and the bridge's own timings — and says where the frame time went. Keep playing while it runs. Same redaction as below.</p>
        </div>
        <div className="flex shrink-0 gap-2">
          <Button type="button" variant="outline" disabled={pending.has('scan')}
            onClick={() => run('scan', async () => setScan({ ...await call('performanceScan', {}), url: '' }))}>{pending.has('scan') ? 'Scanning…' : 'Run scan'}</Button>
          <Button type="button" variant="outline" disabled={pending.has('scan')}
            onClick={() => run('scan', async () => {
              const result = await call('performanceScan', { upload: true });
              setScan(result);
              try { await navigator.clipboard.writeText(result.url); notify('Scan link copied'); } catch { notify('Scan uploaded'); }
            })}>Run &amp; upload</Button>
        </div>
      </div>
      {scan?.url && <p className="text-sm break-all">Share this link: <a href={scan.url} target="_blank" rel="noreferrer" className="underline">{scan.url}</a></p>}
      {scan && <textarea readOnly value={scan.bundle} rows={16} aria-label="Performance scan"
        className="w-full rounded-md border bg-secondary/40 p-3 font-mono text-xs" />}
    </div>}
    <div className="space-y-3 border-t pt-5">
      <div className="flex items-center justify-between gap-4">
        <div>
          <div>Diagnostics</div>
          <p className="text-xs text-muted-foreground">{windows ? 'Game, runtime' : 'Android, emulator, OpenXR host'} and launcher logs. Preview before sharing: known credentials and Windows identity are redacted, but game output may still contain personal information. Uploads are public and expire after 30 days.</p>
        </div>
        <div className="flex shrink-0 gap-2">
          <Button type="button" variant="outline" disabled={pending.has('diagnostics')}
            onClick={() => run('diagnostics', async () => setReport({ ...await call('diagnostics', { upload: false }), url: '' }))}>Preview</Button>
          <Button type="button" variant="outline" disabled={pending.has('diagnostics') || !report?.bundle || Boolean(report.url)}
            onClick={() => run('diagnostics', async () => {
              const result = await call('diagnostics', { upload: true });
              setReport(result);
              try { await call('copyText', result.url); notify('Log link copied'); } catch { notify('Log uploaded'); }
            })}>Upload &amp; copy link</Button>
        </div>
      </div>
      {field('diagnosticsEndpoint', 'Upload endpoint', { placeholder: 'Optional https:// URL — blank uses the public paste service' })}
      {report?.url && <p className="text-sm break-all">Share this link: <a href={report.url} target="_blank" rel="noreferrer" className="underline">{report.url}</a></p>}
      {report && !report.url && <>
        <p className="text-xs text-muted-foreground">Nothing has been uploaded. Review the bundle, then use Upload.</p>
        <textarea readOnly value={report.bundle} rows={14} aria-label="Diagnostics bundle"
          className="w-full rounded-md border bg-secondary/40 p-3 font-mono text-xs" />
      </>}
    </div>
    <Button type="submit" disabled={!dirty || state.busy || Boolean(state.running) || pending.has('settings') || state.jobs.some(j => activeStatuses.includes(j.status))}>Save</Button>
  </form>;
}
