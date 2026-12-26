import { useEffect, useState } from 'react';
import { Loader2 } from 'lucide-react';
import { Button } from '@/components/ui/button';
import { Input } from '@/components/ui/input';
import { call } from './common';
import { buildProfile } from '../core/build-profile.mjs';

// Direct mode runs games on Windows without the emulator, so its setup (and
// the hypervisor it needs) can be skipped. The SDK license still applies to
// the Android system libraries direct mode downloads.
function DirectModeSkip({ setup, invoke, directory, licensed, accepted, setAccepted, hypervisor = false }) {
  const [ownAccepted, setOwnAccepted] = useState(false);
  const [skipping, setSkipping] = useState(false);
  const shared = setAccepted !== undefined;
  const agreed = licensed || (shared ? accepted : ownAccepted);
  const skip = async () => {
    setSkipping(true);
    try { await invoke('setupSkip', { directory, accepted: agreed }); } finally { setSkipping(false); }
  };
  return <div className="space-y-3 rounded-lg border p-4" data-setup-skip>
    <p className="font-medium">Skip the Android emulator</p>
    <p className="text-sm text-muted-foreground">Use direct mode instead: games run on Windows without the emulator{hypervisor ? ', so Windows Hypervisor Platform is not needed' : ''}. Direct mode plays APKs patched with ovrport and downloads 810 MB of Android system libraries the first time you play. You can set up the emulator later in Settings.</p>
    {!licensed && !shared && <label className="flex items-start gap-3 text-sm"><input id="skip-license" type="checkbox" checked={ownAccepted} onChange={e => setOwnAccepted(e.target.checked)} className="mt-1" /><span>I accept the <button className="underline" onClick={e => { e.preventDefault(); invoke('setupLicense'); }}>Android SDK license</button>.</span></label>}
    <Button variant="outline" data-setup-skip-button disabled={skipping || setup.active || !agreed} onClick={skip}>{skipping ? 'Preparing direct mode…' : 'Skip and use direct mode'}</Button>
  </div>;
}

export function SetupScreen({ setup }) {
  return setup.backend === 'frame' ? <FrameSetupScreen setup={setup} /> : setup.backend === 'waydroid' ? <WaydroidSetupScreen setup={setup} />
    : setup.backend === 'hle' && setup.host === 'windows' ? <HleWindowsSetupScreen setup={setup} />
    : setup.backend === 'hle' ? <HleSetupScreen setup={setup} />
    : !buildProfile.emulatorEnabled || setup.emulatorDisabled ? <DirectSetupScreen setup={setup} /> : <LegacySetupScreen setup={setup} />;
}
// macOS and Windows: what the HLE runtime needs (core/hle.mjs, HleSetup.inspectHle),
// for setup and Settings. only: a filter for the checks to show.
export function HleFacts({ hle, only = () => true }) {
  const checks = hle?.checks.filter(only);
  if (!checks?.length) return null;
  return <ul className="space-y-2 text-sm" data-hle-checks>{checks.map(check => <li key={check.id} data-check={check.id} data-ok={check.ok}>
    <div className="flex gap-2"><span aria-hidden="true">{check.ok ? '✓' : check.required ? '✗' : '–'}</span><span className="font-medium">{check.label}</span>
      {!check.required && <span className="text-muted-foreground">({check.note || 'optional'})</span>}</div>
    {check.ok ? <p className="ml-6 break-all text-xs text-muted-foreground">{check.detail}</p> : <p className="ml-6 text-xs text-muted-foreground">{check.help}</p>}
  </li>)}</ul>;
}
function HleSetupScreen({ setup }) {
  const [checking, setChecking] = useState(false);
  const [starting, setStarting] = useState(false);
  const [accepted, setAccepted] = useState(false);
  const [error, setError] = useState('');
  const check = async () => {
    setChecking(true); setError('');
    try { await call('setupCheck'); } catch (e) { setError(e.message); } finally { setChecking(false); }
  };
  const start = async skipAngle => {
    setStarting(true); setError('');
    try { await call('setupStart', { accepted, skipAngle }); } catch (e) { setError(e.message); } finally { setStarting(false); }
  };
  const jdkMissing = setup.hle?.checks?.some(check => check.id === 'jdk' && !check.ok);
  const angleMissing = setup.hle?.checks?.some(check => check.id === 'angle' && !check.ok);
  const busy = checking || starting || setup.active;
  const percent = setup.total ? Math.min(100, Math.round(100 * setup.received / setup.total)) : 0;
  return <main className="flex min-h-screen items-center justify-center p-6"><section className="w-full max-w-xl space-y-5" aria-label="HLE runtime setup">
    <h1 className="text-xl font-semibold">AXRB-Emulatorless for macOS</h1>
    <p>Games run in AXRB's HLE runtime on this Mac: no emulator, no Android image. Quest games stream to your headset through RinCast's streamer. The app already includes the runtime, framework and MoltenVK. A Java runtime and, for OpenGL ES games, ANGLE are installed into your Application Support folder on first launch. Homebrew is not required.</p>
    {setup.phase === 'checking' ? <div className="flex items-center gap-3" role="status"><Loader2 className="size-4 animate-spin" />Checking the HLE runtime…</div> : <>
      {setup.phase === 'unsupported' && <p role="alert">At least {buildProfile.minimumMemoryGB} GB of system RAM is required. This Mac reports {Number(setup.memoryGB).toFixed(1)} GB.</p>}
      {setup.phase === 'missing' && <p role="alert" className="font-medium">Some parts the HLE runtime needs are missing. Install them below; they are remembered for later launches.</p>}
      {setup.phase === 'deps' && <p className="font-medium">The runtime is ready for Vulkan games. OpenGL ES games need ANGLE, which can be installed now or later.</p>}
      {setup.phase === 'installing' && <div className="space-y-2" role="status"><div className="flex items-center gap-3"><Loader2 className="size-4 animate-spin" />Installing runtime components…</div>
        {setup.total > 0 && <progress max="100" value={percent} aria-label="Download progress" />}</div>}
      <HleFacts hle={setup.hle} />
      {jdkMissing && <p className="text-sm text-muted-foreground">Eclipse Temurin 21 is downloaded from Adoptium (about 200 MB) and kept in {setup.hle?.deps || 'the runtime folder'}.</p>}
      {angleMissing && <label className="flex items-start gap-3 text-sm"><input id="hle-sdk-license" type="checkbox" checked={accepted} onChange={e => setAccepted(e.target.checked)} className="mt-1" /><span>I accept the <a className="underline" href="https://developer.android.com/studio/terms" target="_blank" rel="noreferrer">Android SDK license</a> so AXRB can download Google's emulator package and keep its ANGLE libraries (about 400 MB download, 15 MB kept).</span></label>}
      {(error || setup.error) && <p role="alert">{error || setup.error}</p>}
      {setup.logs?.length > 0 && <pre className="max-h-32 overflow-auto rounded border p-2 text-xs text-muted-foreground">{setup.logs.join('')}</pre>}
      <div className="flex flex-wrap gap-2">
        {jdkMissing && setup.phase !== 'unsupported' && <Button data-setup-start disabled={busy} onClick={() => start(false)}>{busy ? 'Installing…' : 'Install Java and continue'}</Button>}
        {!jdkMissing && angleMissing && setup.phase !== 'unsupported' && <Button data-setup-start disabled={busy || !accepted} onClick={() => start(false)}>{busy ? 'Installing…' : 'Install OpenGL ES (ANGLE)'}</Button>}
        {angleMissing && !jdkMissing && <Button variant="outline" disabled={busy} onClick={() => start(true)}>Skip OpenGL ES for now</Button>}
        <Button variant="outline" disabled={busy} onClick={check}>{checking ? 'Checking…' : 'Check again'}</Button>
      </div>
    </>}
  </section></main>;
}
// One of the folders setup asks for on Windows.
function FolderField({ id, label, value, setValue, recommended, description, disabled, setError }) {
  const browse = async () => {
    try { setError(''); const chosen = await call('chooseFolder'); if (chosen) setValue(chosen); }
    catch (e) { setError(e.message); }
  };
  return <div className="space-y-2">
    <label htmlFor={id} className="text-sm font-medium">{label}</label>
    <div className="flex gap-2"><Input id={id} value={value} disabled={disabled} onChange={e => setValue(e.target.value)} />
      <Button variant="outline" disabled={disabled} onClick={browse} aria-label={`Browse ${label.toLowerCase()}`}>Browse</Button></div>
    <p className="text-xs text-muted-foreground">{description}</p>
    <p className="break-all text-xs text-muted-foreground">Recommended: {recommended}</p>
    <button className="text-xs underline" disabled={disabled || !recommended} onClick={() => setValue(recommended)}>Use recommended</button>
  </div>;
}
// The choice to download ANGLE, for setup and Settings on Windows.
export function AngleChoice({ accepted, setAccepted, disabled }) {
  return <label className="flex items-start gap-3 text-sm" data-angle-choice><input id="hle-sdk-license" type="checkbox" checked={accepted} disabled={disabled} onChange={e => setAccepted(e.target.checked)} className="mt-1" />
    <span>Install OpenGL ES support<span className="block text-xs text-muted-foreground">Needed by games and apps that draw with OpenGL ES instead of Vulkan. AXRB downloads Google's Android Emulator package (420 MB) and keeps only its ANGLE libraries (14 MB). By choosing this you accept the <button type="button" className="underline" onClick={e => { e.preventDefault(); call('setupLicense').catch(() => {}); }}>Android SDK license</button>.</span></span></label>;
}
function HleWindowsSetupScreen({ setup }) {
  const [directory, setDirectory] = useState(setup.directory || '');
  const [downloads, setDownloads] = useState(setup.downloadDirectory || setup.recommendedDownloadDirectory || '');
  const [accepted, setAccepted] = useState(false);
  const [error, setError] = useState('');
  const [busy, setBusy] = useState(false);
  const attempt = async (name, options) => {
    setBusy(true); setError('');
    try { await call(name, options); } catch (e) { setError(e.message); } finally { setBusy(false); }
  };
  const absent = id => setup.hle?.checks.some(check => check.id === id && !check.ok);
  const jdkMissing = absent('jdk'), angleMissing = absent('angle');
  const working = busy || setup.active, asking = ['install', 'deps'].includes(setup.phase);
  const folders = !setup.configured;
  const start = () => attempt('setupStart', { ...(folders ? { runtimeDirectory: directory, downloadDirectory: downloads } : {}), accepted, skipAngle: !accepted });
  const megabytes = value => Math.round(value / 1e6);
  return <main className="flex min-h-screen items-center justify-center p-6"><section className="w-full max-w-xl space-y-5" aria-label="HLE runtime setup">
    <h1 className="text-xl font-semibold">AXRB-Emulatorless</h1>
    <p>Quest games and other Android apps run in AXRB's own runtime on this PC, without an emulator or an Android image. VR games appear in your headset through the PC's OpenXR runtime, such as SteamVR or Meta Quest Link.</p>
    <p className="text-sm text-muted-foreground">Requires Windows x64, a GPU with Vulkan support, and at least {buildProfile.minimumMemoryGB} GB of system RAM.</p>
    {setup.phase === 'checking' && <div className="flex items-center gap-3" role="status"><Loader2 className="size-4 animate-spin" />Checking this PC…</div>}
    {setup.phase === 'unsupported' && <p role="alert">At least {buildProfile.minimumMemoryGB} GB of system RAM is required. This PC reports {Number(setup.memoryGB).toFixed(1)} GB.</p>}
    {setup.phase === 'missing' && <><p role="alert" className="font-medium">This installation of AXRB-Emulatorless is incomplete.</p>
      <HleFacts hle={setup.hle} only={check => check.required && check.id !== 'jdk' && !check.ok} /></>}
    {setup.phase === 'installing' && <div className="space-y-2" role="status">
      <div className="flex items-center gap-3"><Loader2 className="size-4 animate-spin" />{setup.logs?.at(-1)?.trim() || 'Installing…'}</div>
      {setup.total > 0 && setup.received < setup.total && <><progress className="w-full" max={setup.total} value={setup.received} aria-label="Download progress" />
        <p className="text-xs text-muted-foreground tabular-nums">{megabytes(setup.received)} of {megabytes(setup.total)} MB</p></>}
      <Button variant="outline" onClick={() => call('setupCancel').catch(() => {})}>Cancel</Button>
    </div>}
    {asking && <>
      {folders && <>
        <FolderField id="runtime-directory" label="Runtime data folder" value={directory} setValue={setDirectory} recommended={setup.recommendedDirectory || setup.directory} disabled={working} setError={setError}
          description="Installed games with their saves, and Java. Each installed game needs its full size here. The exact folder shown will be used." />
        <FolderField id="download-directory" label="Game downloads folder" value={downloads} setValue={setDownloads} recommended={setup.recommendedDownloadDirectory} disabled={working} setError={setError}
          description="Downloaded games and imported ZIPs." />
      </>}
      {jdkMissing && <p className="text-sm" data-jdk-download>Setup downloads Java 21 (Eclipse Temurin, 205 MB, 345 MB unpacked) from Adoptium into the runtime data folder. AXRB needs exactly the version it was built with; another Java on this PC is left alone.</p>}
      {angleMissing && <AngleChoice accepted={accepted} setAccepted={setAccepted} disabled={working} />}
      {angleMissing && !accepted && <p className="text-xs text-muted-foreground">You can also add OpenGL ES support later in Settings.</p>}
      <HleFacts hle={setup.hle} only={check => !check.ok && !['jdk', 'angle'].includes(check.id)} />
    </>}
    {(error || setup.error) && !setup.active && <p role="alert" className="break-words text-sm text-destructive">{error || setup.error}</p>}
    <div className="flex flex-wrap gap-2">
      {asking && <Button data-setup-start disabled={working || (folders && (!directory.trim() || !downloads.trim()))} onClick={start}>{jdkMissing || accepted ? 'Download and continue' : 'Continue'}</Button>}
      {!['checking', 'installing'].includes(setup.phase) && <Button variant="outline" disabled={working} onClick={() => attempt('setupCheck')}>Check again</Button>}
    </div>
  </section></main>;
}
const gigabytes = value => value === null || value === undefined ? 'unknown' : `${(value / 1024 ** 3).toFixed(1)} GB`;
// The Steam Frame's state, for setup and Settings.
export function FrameFacts({ frame }) {
  if (!frame) return null;
  const compat = frame.compat?.present ? 'included' : frame.compat?.library === 'placeholder' ? 'missing from this build (placeholder)' : 'missing from this build';
  return <dl className="grid grid-cols-[max-content_1fr] gap-x-4 gap-y-1 text-sm" data-frame-status>
    <dt className="text-muted-foreground">Steam</dt><dd className="break-all">{frame.steamRoot ? `${frame.steamRunning ? 'running' : 'not running'} (${frame.steamRoot})` : 'not found'}</dd>
    <dt className="text-muted-foreground">Lepton</dt><dd className="break-all">{frame.lepton?.installed ? frame.lepton.directory : frame.lepton?.detail || 'not installed'}</dd>
    <dt className="text-muted-foreground">Steam accounts</dt><dd>{frame.accounts?.length ? frame.accounts.map(account => account.name).join(', ') : 'none found'}</dd>
    <dt className="text-muted-foreground">Free space</dt><dd>{gigabytes(frame.freeBytes)}</dd>
    <dt className="text-muted-foreground">Java</dt><dd>{frame.java || 'not found'}</dd>
    <dt className="text-muted-foreground">OpenXR compatibility layer</dt><dd className={frame.compat?.present ? '' : 'text-destructive'}>{compat}</dd>
  </dl>;
}
function FrameSetupScreen({ setup }) {
  const [directory, setDirectory] = useState(setup.directory || '');
  const [downloads, setDownloads] = useState(setup.downloadDirectory || setup.recommendedDownloadDirectory || '');
  const frame = setup.frame;
  const [account, setAccount] = useState(null);
  const [error, setError] = useState('');
  const [starting, setStarting] = useState(false);
  const invoke = async (name, value) => { try { setError(''); return await call(name, value); } catch (e) { setError(e.message); } };
  const chosen = account ?? frame?.account ?? '';
  const browse = async setter => { const value = await invoke('chooseFolder'); if (value) setter(value); };
  const folder = (id, label, value, setter, description) => <div className="space-y-2">
    <label htmlFor={id} className="text-sm font-medium">{label}</label>
    <div className="flex gap-2"><Input id={id} value={value} disabled={starting} onChange={e => setter(e.target.value)} />
      <Button variant="outline" disabled={starting} onClick={() => browse(setter)} aria-label={`Browse ${label.toLowerCase()}`}>Browse</Button></div>
    <p className="text-xs text-muted-foreground">{description}</p>
  </div>;
  const start = async () => {
    setStarting(true);
    try { await invoke('setupStart', { runtimeDirectory: directory, downloadDirectory: downloads, ...(chosen ? { account: chosen } : {}) }); }
    finally { setStarting(false); }
  };
  return <main className="flex min-h-screen items-center justify-center p-6"><section className="w-full max-w-2xl space-y-5" aria-label="Steam Frame setup">
    <h1 className="text-xl font-semibold">AXRB-Emulatorless for Steam Frame</h1>
    <p>Quest games run in Lepton, Valve's Android container, with SteamVR's OpenXR runtime. AXRB patches each game with OVRPort, adds its OpenXR compatibility layer, installs it for Lepton and adds it to your Steam library.</p>
    {setup.phase === 'checking' ? <div className="flex items-center gap-3" role="status"><Loader2 className="size-4 animate-spin" />Checking Steam and Lepton…</div> : <>
      <FrameFacts frame={frame} />
      {setup.phase === 'steam-missing' && <p role="alert" className="font-medium">Steam was not found in this account's home folder. Start Steam once, then check again.</p>}
      {setup.phase === 'lepton-missing' && <div className="space-y-2" role="alert">
        <p className="font-medium">Lepton is not installed.</p>
        <p className="text-sm text-muted-foreground">Lepton is a free Steam app. Install it from Steam, wait for the download to finish, then check again.</p>
        <Button variant="outline" onClick={() => invoke('frameInstallLepton')}>Install Lepton</Button>
      </div>}
      {setup.phase === 'install' && <>
        {folder('runtime-directory', 'Runtime data folder', directory, setDirectory, 'Logs and launcher data. Games are installed in ~/Applications/axrb-frame.')}
        {folder('download-directory', 'Game downloads folder', downloads, setDownloads, 'Downloaded games, imported ZIPs, and patched APKs.')}
        {frame?.accounts?.length > 0 && <div className="space-y-2">
          <label htmlFor="frame-setup-account" className="text-sm font-medium">Steam account for game shortcuts</label>
          <select id="frame-setup-account" className="w-full rounded-md border bg-background p-2" value={chosen} onChange={e => setAccount(e.target.value)}>
            {frame.accounts.map(item => <option key={item.id} value={item.id}>{item.name}{item.mostRecent ? ' (signed in last)' : ''}</option>)}
          </select>
        </div>}
        <p className="text-xs text-muted-foreground">Choose the OVRPort CLI (a .jar) in Settings after setup. It runs with the Java included in AXRB.</p>
        <Button data-setup-start disabled={starting || !directory.trim() || !downloads.trim()} onClick={start}>{starting ? 'Preparing…' : 'Continue'}</Button>
      </>}
      <Button variant="ghost" className="ml-2" disabled={starting} onClick={() => invoke('setupCheck')}>Check again</Button>
    </>}
    {(error || setup.error) && <p role="alert" className="break-words text-sm text-destructive">{error || setup.error}</p>}
  </section></main>;
}
// What Waydroid reported, for setup and Settings.
export function WaydroidFacts({ waydroid }) {
  if (!waydroid) return null;
  const yes = value => value === null || value === undefined ? 'unknown' : value ? 'installed' : 'not installed';
  return <dl className="grid grid-cols-[max-content_1fr] gap-x-4 gap-y-1 text-sm" data-waydroid-status>
    <dt className="text-muted-foreground">Waydroid</dt><dd>{waydroid.installed ? waydroid.version || 'installed (version unknown)' : 'not installed'}</dd>
    {waydroid.installed && <>
      <dt className="text-muted-foreground">Android image</dt><dd>{waydroid.initialized === false ? 'not initialized' : waydroid.image || (waydroid.initialized ? 'initialized' : 'unknown')}</dd>
      <dt className="text-muted-foreground">Session</dt><dd>{waydroid.session || 'unknown'}</dd>
      <dt className="text-muted-foreground">Digitalis bridge</dt><dd>{yes(waydroid.bridge)}</dd>
      <dt className="text-muted-foreground">AXRB runtime</dt><dd>{yes(waydroid.runtime)}</dd>
      {waydroid.ip && <><dt className="text-muted-foreground">Container</dt><dd>{waydroid.ip}{waydroid.gateway ? ` (host ${waydroid.gateway})` : ''}</dd></>}
    </>}
    {waydroid.adb === false && <><dt className="text-muted-foreground">adb</dt><dd className="text-destructive">not installed</dd></>}
    {waydroid.helperError && <><dt className="text-muted-foreground">Helper</dt><dd className="break-words text-destructive">{waydroid.helperError}</dd></>}
    {waydroid.warning && <><dt className="text-muted-foreground">Warning</dt><dd className="break-words">{waydroid.warning}</dd></>}
  </dl>;
}
export function WaydroidResourceWarning({ waydroid }) {
  const bad = Object.values(waydroid?.resources || {}).filter(item => item.state !== 'ok');
  if (!bad.length) return null;
  return <div role="alert" className="space-y-1 rounded-md border border-destructive p-3 text-sm" data-waydroid-resources>
    <p className="font-medium">This build is missing Linux runtime files</p>
    <ul className="list-disc pl-5">{bad.map(item => <li key={item.path} className="break-all">{item.label}: {item.state} ({item.path})</li>)}</ul>
  </div>;
}
function WaydroidSetupScreen({ setup }) {
  const [directory, setDirectory] = useState(setup.directory || '');
  const [downloads, setDownloads] = useState(setup.downloadDirectory || setup.recommendedDownloadDirectory || '');
  const waydroid = setup.waydroid;
  const [image, setImage] = useState(null);
  const [confirmed, setConfirmed] = useState(false);
  const [error, setError] = useState('');
  const [starting, setStarting] = useState(false);
  const [now, setNow] = useState(Date.now());
  useEffect(() => {
    if (!setup.active || !setup.startedAt) return undefined;
    const timer = setInterval(() => setNow(Date.now()), 1000);
    return () => clearInterval(timer);
  }, [setup.active, setup.startedAt]);
  const invoke = async (name, value) => { try { setError(''); return await call(name, value); } catch (e) { setError(e.message); } };
  // An installed AXRB setup can keep its image; a fresh Waydroid gets the Android 16 image.
  const choice = image ?? (waydroid?.initialized && waydroid?.android16 !== false && waydroid?.bridge !== false ? 'keep' : 'a16');
  // Unless Waydroid reports no image, installing one may replace existing data.
  const replacing = choice === 'a16' && waydroid?.initialized !== false;
  const browse = async setter => { const value = await invoke('chooseFolder'); if (value) setter(value); };
  const folder = (id, label, value, setter, recommended, description) => <div className="space-y-2">
    <label htmlFor={id} className="text-sm font-medium">{label}</label>
    <div className="flex gap-2"><Input id={id} value={value} disabled={starting} onChange={e => setter(e.target.value)} />
      <Button variant="outline" disabled={starting} onClick={() => browse(setter)} aria-label={`Browse ${label.toLowerCase()}`}>Browse</Button></div>
    <p className="text-xs text-muted-foreground">{description}</p>
    {recommended && <button className="text-xs underline" disabled={starting} onClick={() => setter(recommended)}>Use recommended ({recommended})</button>}
  </div>;
  const start = async () => {
    setStarting(true);
    try { await invoke('setupStart', { runtimeDirectory: directory, downloadDirectory: downloads, image: choice, confirmReplace: confirmed }); }
    finally { setStarting(false); }
  };
  const elapsed = setup.active && setup.startedAt ? Math.max(0, Math.floor((now - setup.startedAt) / 1000)) : 0;
  const installHelp = <div className="space-y-2 text-sm">
    <p>Install Waydroid {setup.minimumWaydroid} or later from your distribution, then check again:</p>
    <ul className="space-y-1">{(setup.installHelp || []).map(item => <li key={item.distro}><span className="text-muted-foreground">{item.distro}:</span> <code className="break-all rounded bg-muted px-1.5 py-0.5 text-xs">{item.command}</code></li>)}</ul>
    <p className="text-xs text-muted-foreground">Debian and Ubuntu packages are often older than {setup.minimumWaydroid}; the repository script above installs the current release. See <span className="underline">https://docs.waydro.id</span> for other distributions.</p>
  </div>;
  return <main className="flex min-h-screen items-center justify-center p-6"><section className="w-full max-w-2xl space-y-5" aria-label="Waydroid setup">
    <h1 className="text-xl font-semibold">AXRB-Emulatorless for Linux</h1>
    <p>Games run in Waydroid, an Android 16 container on your Linux kernel, with the Digitalis ARM64 bridge and the AXRB OpenXR runtime.</p>
    <p className="text-sm text-muted-foreground">Requires a Wayland session, a GPU with Mesa drivers (AMD, Intel; NVIDIA only with nouveau), an OpenXR runtime with a headset (SteamVR, Monado, WiVRn or ALVR), and at least {buildProfile.minimumMemoryGB} GB of RAM. The proprietary NVIDIA driver is not supported by Waydroid.</p>
    {setup.phase === 'checking' ? <div className="flex items-center gap-3" role="status"><Loader2 className="size-4 animate-spin" />Checking Waydroid…</div>
    : setup.phase === 'unsupported' ? <p role="alert">At least {buildProfile.minimumMemoryGB} GB of system RAM is required. This PC reports {Number(setup.memoryGB).toFixed(1)} GB.</p>
    : setup.phase === 'waydroid-missing' ? <><p role="alert" className="font-medium">{[!waydroid?.installed && 'Waydroid', waydroid?.installed && waydroid?.adb === false && 'adb'].filter(Boolean).join(' and ') || 'Waydroid'} is not installed.</p>{waydroid?.installed && <p className="text-sm text-muted-foreground">AXRB reaches Android in Waydroid through adb (package adb or android-tools).</p>}{waydroid?.version && !waydroid.supported && <p role="alert" className="font-medium">Waydroid {waydroid.version} is also too old; AXRB needs {setup.minimumWaydroid} or later.</p>}{installHelp}<Button variant="outline" onClick={() => invoke('setupCheck')}>Check again</Button></>
    : setup.phase === 'waydroid-old' ? <><p role="alert" className="font-medium">Waydroid {waydroid?.version} is too old. AXRB needs {setup.minimumWaydroid} or later.</p>{installHelp}<Button variant="outline" onClick={() => invoke('setupCheck')}>Check again</Button></>
    : setup.active ? <>
      <div className="flex items-center gap-3" role="status"><Loader2 className="size-4 animate-spin" /><span>Setting up Waydroid</span><span className="ml-auto tabular-nums text-sm text-muted-foreground" aria-label="Elapsed time">{Math.floor(elapsed / 60)}:{String(elapsed % 60).padStart(2, '0')}</span></div>
      <p className="text-sm text-muted-foreground">Approve the administrator prompt when it appears. Downloading and initializing the Android image can take a while.</p>
      {setup.logs?.length > 0 && <pre aria-label="Setup log" className="max-h-64 overflow-auto rounded-md bg-muted p-3 text-[11px] leading-4 whitespace-pre-wrap">{setup.logs.join('\n')}</pre>}
      <Button variant="outline" onClick={() => invoke('setupCancel')}>Cancel</Button>
    </> : <>
      <WaydroidFacts waydroid={waydroid} />
      <WaydroidResourceWarning waydroid={waydroid} />
      {waydroid && !waydroid.wayland && <p role="alert" className="text-sm">No Wayland session was detected. Waydroid needs one; log in to a Wayland session before playing.</p>}
      {folder('runtime-directory', 'Runtime data folder', directory, setDirectory, setup.recommendedDirectory, 'Logs and staging files. Android data lives in Waydroid.')}
      {folder('download-directory', 'Game downloads folder', downloads, setDownloads, setup.recommendedDownloadDirectory, 'Downloaded games, imported ZIPs, and patched APKs.')}
      <fieldset className="space-y-2 rounded-lg border p-4 text-sm" data-waydroid-image>
        <legend className="px-1 font-medium">Android image</legend>
        <label className="flex items-start gap-3"><input type="radio" name="waydroid-image" className="mt-1" checked={choice === 'a16'} onChange={() => { setImage('a16'); setConfirmed(false); }} />
          <span>Install the Android 16 image (LineageOS 23.2, WayDroid-ATV) that the Digitalis bridge is built for. Waydroid downloads it from its own update channel.</span></label>
        <label className="flex items-start gap-3"><input type="radio" name="waydroid-image" className="mt-1" checked={choice === 'keep'} disabled={waydroid?.initialized === false} onChange={() => setImage('keep')} />
          <span>Keep the current image{waydroid?.image ? ` (${waydroid.image})` : ''}.{waydroid?.android16 === false ? ' It is not the Android 16 image the bridge needs, so games will not run on it.' : ' Only works if it is that Android 16 image.'}</span></label>
        {replacing && <label className="flex items-start gap-3 rounded-md border border-destructive p-3"><input id="waydroid-confirm-replace" type="checkbox" className="mt-1" checked={confirmed} onChange={e => setConfirmed(e.target.checked)} />
          <span><strong>This replaces your existing Waydroid image and erases its Android data</strong>: every app installed in Waydroid and its saves. I understand.</span></label>}
      </fieldset>
      <p className="text-xs text-muted-foreground">Setup installs the Digitalis bridge into Waydroid's system overlay and the AXRB runtime app. It needs administrator rights and asks for them through your desktop's password prompt (pkexec).</p>
      <Button data-setup-start disabled={starting || !directory.trim() || !downloads.trim() || (replacing && !confirmed) || !waydroid?.installed}
        onClick={start}>{starting ? 'Starting…' : ['error', 'cancelled'].includes(setup.phase) ? 'Retry setup' : 'Set up Waydroid'}</Button>
      <Button variant="ghost" className="ml-2" disabled={starting} onClick={() => invoke('setupCheck')}>Check again</Button>
    </>}
    {(error || setup.error) && <p role="alert" className="break-words text-sm text-destructive">{error || setup.error}</p>}
  </section></main>;
}
function DirectSetupScreen({ setup }) {
  const [directory, setDirectory] = useState(setup.directory || '');
  const [downloads, setDownloads] = useState(setup.downloadDirectory || setup.recommendedDownloadDirectory || '');
  const [accepted, setAccepted] = useState(false);
  const [error, setError] = useState('');
  const [starting, setStarting] = useState(false);
  const start = async () => {
    setStarting(true); setError('');
    try { await call('setupStart', { runtimeDirectory: directory, downloadDirectory: downloads, accepted }); } catch (e) { setError(e.message); }
    finally { setStarting(false); }
  };
  const folder = (id, label, value, setValue, recommended, description) =>
    <FolderField id={id} label={label} value={value} setValue={setValue} recommended={recommended} description={description} disabled={starting} setError={setError} />;
  return <main className="flex min-h-screen items-center justify-center p-6"><section className="w-full max-w-xl space-y-5" aria-label="Direct runtime setup">
    <h1 className="text-xl font-semibold">AXRB-Emulatorless</h1>
    <p>Run APKs with the Android framework directly on Windows. Android system libraries download automatically the first time you play.</p>
    <p className="text-sm text-muted-foreground">Requires Windows x64, a GPU with Vulkan support, and at least {buildProfile.minimumMemoryGB} GB of system RAM. Memory is allocated as needed.</p>
    {setup.phase === 'unsupported' && <p role="alert">At least {buildProfile.minimumMemoryGB} GB of system RAM is required. This PC reports {Number(setup.memoryGB).toFixed(1)} GB.</p>}
    {folder('runtime-directory', 'Runtime data folder', directory, setDirectory, setup.recommendedDirectory || setup.directory,
      'Android system libraries, game saves, and runtime files. The exact folder shown will be used.')}
    {folder('download-directory', 'Game downloads folder', downloads, setDownloads, setup.recommendedDownloadDirectory,
      'Downloaded games, imported ZIPs, and patched APKs.')}
    <label className="flex gap-3 text-sm"><input type="checkbox" checked={accepted} onChange={e => setAccepted(e.target.checked)} /><span>I accept the <button className="underline" onClick={() => call('setupLicense')}>Android SDK license</button> for the Android system libraries.</span></label>
    {error && <p role="alert">{error}</p>}
    <Button disabled={!accepted || !directory.trim() || !downloads.trim() || starting || setup.phase === 'unsupported' || setup.phase === 'checking'} onClick={start}>{starting ? 'Preparing...' : 'Continue'}</Button>
  </section></main>;
}
function LegacySetupScreen({ setup }) {
  const current = setup.current;
  const [newDirectory, setDirectory] = useState(null);
  const normalizeDirectory = value => String(value || '').replaceAll('/', '\\').replace(/[\\]+$/, '').toLowerCase();
  // Resume a selected new disk after failure; keep an explicit reuse choice
  // through status refreshes for the same current disk.
  const [reuseChoice, setReuseChoice] = useState(null);
  const useCurrent = Boolean(current) && (reuseChoice?.directory === current.directory
    ? reuseChoice.enabled : normalizeDirectory(current.directory) === normalizeDirectory(setup.directory));
  const directory = newDirectory ?? (current && normalizeDirectory(current.directory) === normalizeDirectory(setup.directory)
    ? '' : setup.directory.replace(/[\\/]AXRB Runtime$/, '').replace(/^([A-Za-z]:)$/, '$1\\'));
  const [accepted, setAccepted] = useState(false);
  const [storageGB, setStorageGB] = useState(setup.storageGB ?? 32);
  const selectedStorageGB = useCurrent ? current.storageGB : storageGB;
  const validStorage = Number.isInteger(selectedStorageGB) && selectedStorageGB >= 8 && selectedStorageGB <= 256;
  const [error, setError] = useState('');
  const [archives, setArchives] = useState([]);
  const [selectingArchives, setSelectingArchives] = useState(false);
  const [starting, setStarting] = useState(false);
  const [forceReinstall, setForceReinstall] = useState(false);
  const [now, setNow] = useState(Date.now());
  useEffect(() => {
    if (!setup.active || !setup.startedAt) return undefined;
    const timer = setInterval(() => setNow(Date.now()), 1000);
    return () => clearInterval(timer);
  }, [setup.active, setup.startedAt]);
  const invoke = async (name, value) => { try { setError(''); return await call(name, value); } catch (e) { setError(e.message); } };
  const percent = setup.total ? Math.min(100, Math.floor(setup.completed / setup.total * 100)) : 0;
  const elapsed = setup.active && setup.startedAt ? Math.max(0, Math.floor((now - setup.startedAt) / 1000)) : 0;
  const elapsedText = `${Math.floor(elapsed / 60)}:${String(elapsed % 60).padStart(2, '0')}`;
  const labels = { checking: 'Checking your PC', download: 'Downloading', verify: 'Verifying download', extract: 'Extracting', boot: 'Preparing Android' };
  const target = useCurrent ? current.directory : `${directory.replace(/[\\/]+$/, '')}\\AXRB Runtime`;
  const inspected = useCurrent ? setup.currentNeeds ?? setup.needs : setup.needs;
  const needs = inspected && normalizeDirectory(inspected.directory) === normalizeDirectory(target) ? inspected : null;
  const missing = needs?.components.filter(component => useCurrent || !archives.some(archive => archive.id === component.id));
  const downloadBytes = missing?.reduce((bytes, component) => bytes + component.size, 0);
  const sizeText = bytes => bytes >= 1024 ** 3 ? `${(bytes / 1024 ** 3).toFixed(1)} GB` : `${Math.ceil(bytes / 1024 ** 2)} MB`;
  const licenseNeeded = !needs?.licensed || Boolean(needs.components.length);
  const steps = !needs ? [] : [
    ...(missing.length ? [`Download ${missing.map(component => component.name).join(', ')} (${sizeText(downloadBytes)})`] : []),
    ...(!useCurrent && archives.length ? [`Use ${archives.length} verified local setup archive${archives.length === 1 ? '' : 's'}`] : []),
    ...(needs.avd ? ['Create the Android virtual device configuration'] : []),
    ...(!needs.android ? ['Create Android storage'] : []),
    ...(needs.moved ? ['Update the moved virtual device paths and discard its old quick-boot snapshot'] : []),
    ...(needs.runtime ? ['Install this build’s AXRB runtime app in Android (no download)'] : []),
  ];
  const selectArchives = async () => {
    setSelectingArchives(true);
    try { const selected = await invoke('chooseSetupArchives'); if (selected) setArchives(selected); }
    finally { setSelectingArchives(false); }
  };
  const start = async () => {
    setStarting(true);
    try { await invoke('setupStart', { directory, accepted: licenseNeeded ? accepted : true,
      storageGB: selectedStorageGB, useCurrent, archives: useCurrent ? [] : archives.map(archive => archive.path),
      forceReinstall: setup.debug && needs?.runtime ? forceReinstall : false }); }
    finally { setStarting(false); }
  };
  return <main className="flex min-h-screen items-center justify-center p-6"><section className="w-full max-w-4xl space-y-4" aria-label="Runtime setup">
    <h1 className="text-xl font-semibold">AXRB</h1>
    {setup.phase === 'unsupported' ? <>
      <p>This build requires a Windows x64 PC, an AMD or NVIDIA GPU, and at least 12 GB RAM.</p>
      <p className="text-sm text-muted-foreground">{setup.hardware?.gpu} · {setup.hardware?.memoryGB} GB RAM</p>
      <Button variant="outline" onClick={() => invoke('setupCheck')}>Check again</Button>
    </> : setup.phase === 'hypervisor' ? <>
      <p>Enable Windows Hypervisor Platform to run Android.</p>
      <ol className="list-decimal space-y-2 pl-5 text-sm text-muted-foreground"><li>Open the Windows Start menu, search for <strong>Turn Windows features on or off</strong>, and open it.</li><li>Select <strong>Windows Hypervisor Platform</strong>, click <strong>OK</strong>, and wait for Windows to apply the change.</li><li>Restart your PC, then reopen AXRB.</li><li>If it remains unavailable, enable Intel VT-x or AMD SVM in your BIOS/UEFI settings.</li></ol>
      <Button variant="outline" onClick={() => invoke('setupCheck')}>Check again</Button>
      <DirectModeSkip setup={setup} invoke={invoke} licensed={Boolean(setup.needs?.licensed)} hypervisor />
    </> : setup.active || setup.phase === 'checking' ? <>
      <div className="flex items-center gap-3" role="status"><Loader2 className="size-4 animate-spin" /><span>{labels[setup.phase] || setup.phase}{setup.component ? ` · ${setup.component}` : ''}</span>{setup.active && <span className="ml-auto tabular-nums text-sm text-muted-foreground" aria-label="Elapsed time">{elapsedText}</span>}</div>
      {setup.total > 0 && <><progress aria-label="Setup progress" value={setup.completed} max={setup.total} className="h-2 w-full accent-primary" /><div className="flex justify-between text-sm text-muted-foreground"><span>{setup.phase === 'download' ? `${(setup.completed / 1024 ** 2).toFixed(0)} / ${(setup.total / 1024 ** 2).toFixed(0)} MB` : 'Files'}</span><span>{percent}%</span></div></>}
      {setup.phase === 'boot' && <p className="text-sm text-muted-foreground">First boot usually takes a few minutes. Setup reports a problem here if one needs your attention.</p>}
      {/* The startup transcript quotes adb's transient "offline" and "failed"
          checks, which read as failures to anyone not debugging a boot. */}
      {setup.phase === 'boot' && setup.logs?.length > 0 && <details open={setup.debug} className="text-xs text-muted-foreground">
        <summary className="cursor-pointer">Technical details (retries and errors here are normal while Android starts)</summary>
        <pre aria-label="Android startup log" className="mt-2 max-h-56 overflow-auto rounded-md bg-muted p-3 text-[11px] leading-4 whitespace-pre-wrap">{setup.logs.join('\n')}</pre>
      </details>}
      {setup.active && <Button variant="outline" disabled={setup.cancelling} onClick={() => invoke('setupCancel')}>{setup.cancelling ? 'Stopping setup…' : 'Cancel'}</Button>}
    </> : <>
      <p>{useCurrent ? 'Set up AXRB using your existing Android disk.' : 'Set up Android 16 and the emulator.'}</p>
      <div className="grid gap-6 md:grid-cols-2"><div className="space-y-4">
      {current && <div className="space-y-3 rounded-lg border p-4">
        <label className="flex items-start gap-3 text-sm"><input id="use-current-installation" type="checkbox" checked={useCurrent} onChange={e => { setReuseChoice({ directory: current.directory, enabled: e.target.checked }); setError(''); }} aria-describedby="current-installation" className="mt-1" /><span>Use current Android installation</span></label>
        <div id="current-installation" className="space-y-1 text-sm">
          <p className="font-medium">Current installation</p>
          <p className="break-all text-muted-foreground">{current.directory}</p>
          <p className="text-muted-foreground">{current.storageGB === null ? 'Android disk size is unknown.' : `${current.storageGB} GB Android storage`}</p>
        </div>
      </div>}
      {useCurrent ? <p className="text-sm text-muted-foreground">{current.storageGB === null
        ? 'The disk configuration is missing or unreadable. Restore config.ini, or uncheck the box to install in a new folder.'
        : 'The current disk size, installed games and saves are preserved. Storage can be grown later in Settings.'}</p> : <>
        <div className="space-y-2"><label htmlFor="runtime-folder" className="text-sm">{current ? 'New install folder' : 'Install folder'}</label><div className="flex gap-2"><Input id="runtime-folder" value={directory} onChange={e => setDirectory(e.target.value)} /><Button variant="outline" onClick={async () => { const value = await invoke('chooseFolder'); if (value) setDirectory(value); }}>Browse</Button></div></div>
        <p className="text-xs text-muted-foreground">Setup creates an AXRB Runtime subfolder.{current && ' The old installation stays untouched; its games and saves are not copied.'}</p>
        {setup.portableRoot && <p className="text-xs text-muted-foreground">Portable mode keeps Android inside {setup.portableRoot}. Choose this folder or a subfolder.</p>}
        <div className="space-y-2"><label htmlFor="android-storage" className="text-sm">Android storage (GB)</label><Input id="android-storage" type="number" min="8" max="256" step="8" value={storageGB} onChange={e => setStorageGB(Number(e.target.value))} /></div>
        <p className="text-sm text-muted-foreground">{downloadBytes !== undefined ? `${sizeText(downloadBytes)} still to download. ` : 'Only missing components are downloaded. '}Allow {Math.ceil(storageGB * 1.2 + 14)} GB free for setup. Android checks this space before creating its disk. Downloaded game APKs need additional space.</p>
      </>}
      </div><div className="space-y-4">
        {!useCurrent && <div className="space-y-2" data-setup-archives>
          <div className="flex flex-wrap gap-2">
            <Button variant="outline" disabled={selectingArchives || starting} onClick={selectArchives}>{selectingArchives ? 'Checking selected files…' : 'Use downloaded setup files'}</Button>
            {archives.length > 0 && <Button variant="ghost" disabled={selectingArchives || starting} onClick={() => setArchives([])}>Clear selection</Button>}
          </div>
          {archives.length > 0 && <div role="status" className="text-sm">
            <p>{archives.length} recognized archive{archives.length === 1 ? '' : 's'} selected.</p>
            <ul className="list-disc pl-5">{archives.map(archive => <li key={archive.id} className="break-words">{archive.name} — {archive.path.split(/[\\/]/).at(-1)}</li>)}</ul>
          </div>}
        </div>}
      {steps.length > 0 && <div className="space-y-2 text-sm" data-setup-needs>
        <p>Setup needs to complete:</p>
        <ul className="list-disc space-y-1 pl-5">{steps.map(step => <li key={step}>{step}</li>)}</ul>
        {useCurrent && needs.android && <p className="text-muted-foreground">Installed games and Android storage are kept. A changed AXRB runtime app does not require downloading Android again.</p>}
        {setup.debug && needs.runtime && <label className="flex items-start gap-3 rounded-md border p-3"><input id="setup-force-reinstall" type="checkbox" checked={forceReinstall} onChange={e => setForceReinstall(e.target.checked)} className="mt-1" /><span>Debug: uninstall the existing AXRB runtime app before installing, instead of updating it in place. Use this if setup fails because the runtime app's signing key changed (Android refuses to update an app across a different signing identity).</span></label>}
      </div>}
      </div></div>
      <div className="flex flex-wrap items-center justify-between gap-3">
      {licenseNeeded
        ? <label className="flex items-start gap-3 text-sm"><input id="setup-license" type="checkbox" checked={accepted} onChange={e => setAccepted(e.target.checked)} className="mt-1" /><span>I accept the <button className="underline" onClick={e => { e.preventDefault(); invoke('setupLicense'); }}>Android SDK license</button>.</span></label>
        : <p className="text-xs text-muted-foreground">The Android SDK license was accepted for this runtime, and no SDK components need installing.</p>}
      <Button data-setup-start disabled={starting || selectingArchives || (licenseNeeded && !accepted) || (!useCurrent && !directory) || !validStorage} onClick={start}>{starting ? 'Checking setup files…' : ['error', 'cancelled'].includes(setup.phase) ? 'Retry setup' : useCurrent ? needs ? 'Finish setup' : 'Set up current installation' : archives.length ? 'Set up Android' : 'Download and set up'}</Button>
      {setup.phase === 'error' && <Button variant="outline" className="ml-3" onClick={() => invoke('setupCheck')}>Check again</Button>}
      </div>
      <DirectModeSkip setup={setup} invoke={invoke} directory={useCurrent ? undefined : directory}
        licensed={Boolean(needs?.licensed)} accepted={accepted} setAccepted={setAccepted} />
      <p className="text-xs text-muted-foreground">SteamVR or another active OpenXR runtime is required to play. ovrport is not included; import APKs you have patched separately.</p>
    </>}
    {(error || setup.error) && <p role="alert" className="break-words text-sm text-destructive">{error || setup.error}</p>}
  </section></main>;
}
