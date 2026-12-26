import { useEffect, useRef, useState } from 'react';
import { Download, ExternalLink, Loader2, MoreHorizontal, Plus } from 'lucide-react';
import { Button } from '@/components/ui/button';
import { Input } from '@/components/ui/input';
import { Dialog, DialogContent, DialogTitle } from '@/components/ui/dialog';
import { DropdownMenu, DropdownMenuContent, DropdownMenuItem, DropdownMenuSeparator, DropdownMenuTrigger } from '@/components/ui/dropdown-menu';
import { activeStatuses, bytes, call, Cover, IconButton, InstallProgress } from './common';
import { GameDownload } from './game-download';

const acNexusPackage = 'com.Ubisoft.ACNexusVR';
const acNexusPatches = {
  patch_ac_nexus_no_appsw_72: { label: 'AC Nexus: disable AppSW, 72 FPS target', detail: 'For build 207706. Verified in gameplay; lets the game render each frame and requests 72 Hz.' },
  patch_ac_nexus_no_appsw_90: { label: 'AC Nexus: disable AppSW, 90 FPS target', detail: 'For build 207706. Requests 90 Hz; requires a 90 Hz headset and host connection. Actual FPS depends on performance.' },
};

// What the HLE runtime keeps for this game on Windows. A setting that the installed
// runtime does not know is not shown.
function GameSettings({ game, state, busy, operate }) {
  const [values, setValues] = useState({});
  useEffect(() => {
    let shown = true;
    call('gameSettings', game.id).then(found => { if (shown) setValues(found); }, () => {});
    return () => { shown = false; };
  }, [game.id]);
  const change = (name, value) => operate(async () => setValues(await call('gameSettings', game.id, name, value)));
  const angle = state.setup?.hle?.checks.some(check => check.id === 'angle' && check.ok);
  const disabled = busy || Boolean(state.running);
  if (!(values.textures && angle) && !values.codeCache) return null;
  return <section className="space-y-4 border-t pt-4 text-sm" aria-label="Settings of this game" data-game-settings>
    {values.textures && angle && <div className="space-y-2">
      <label htmlFor="game-textures">Textures in OpenGL ES</label>
      <select id="game-textures" className="w-full rounded-md border bg-background px-3 py-2" value={values.textures} disabled={disabled} aria-describedby="game-textures-help" onChange={e => change('textures', e.target.value)}>
        <option value="exact">Exact (default)</option>
        <option value="small">Small, with a little loss</option>
        <option value="off">Off</option>
      </select>
      <p id="game-textures-help" className="text-xs text-muted-foreground">Try Small if this game fills the graphics memory. With Off, loading can stutter. Games on Vulkan ignore this setting.</p>
    </div>}
    {values.codeCache && <div className="flex items-start justify-between gap-4">
      <div>
        <label htmlFor="game-code-cache">Keep translated code (experimental)</label>
        <p id="game-code-cache-help" className="text-xs text-muted-foreground">The game starts faster from the second time on. This takes up to 512 MB on your drive; turning it off frees them.</p>
      </div>
      <input id="game-code-cache" type="checkbox" role="switch" className="size-4 shrink-0 accent-primary" checked={values.codeCache === 'on'} disabled={disabled} aria-describedby="game-code-cache-help"
        onChange={e => change('codeCache', e.target.checked ? 'on' : 'off')} />
    </div>}
  </section>;
}

export function GameDetails({ game, state, local, onClose, run, pending, setPage, notify }) {
  const returnFocus = useRef(document.activeElement);
  const [extra, setExtra] = useState(null);
  const [choosingDownload, setChoosingDownload] = useState(false);
  const busy = state.busy || pending.has(`game-${game.id}`);
  const activeJob = state.jobs.find(j => j.gameId === game.id && activeStatuses.includes(j.status));
  const running = state.running === game.id;
  // The Linux build installs games into Waydroid and plays them there.
  // Linux (Waydroid) and the Steam Frame (Lepton) install games and play them there.
  // macOS and Windows (the HLE runtime) install each game into a container and play it there too.
  const linux = ['linux', 'frame', 'macos', 'windows'].includes(state.platform);
  const frame = state.platform === 'frame', mac = state.platform === 'macos', windows = state.platform === 'windows';
  // Without the emulator's setup, direct mode is the only way to play.
  const directOnly = !linux && Boolean(state.setup?.directOnly || state.build?.emulatorEnabled === false);
  const installed = game.installed && !directOnly;
  const operate = fn => run(`game-${game.id}`, fn);
  const download = (build, optional) => operate(async () => { await call('download', game.id, build || undefined, optional); onClose(); setPage('downloads'); });
  const install = () => operate(async () => { await call('install', game.id); notify('Installed'); });
  const patch = selected => operate(async () => {
    const result = await call('patch', game.id, selected);
    if (result?.patches) {
      const items = result.patches.filter(item => game.package === acNexusPackage || !acNexusPatches[item.name])
        .map(item => ({ ...item, selected: game.package === acNexusPackage && item.name === 'patch_ac_nexus_no_appsw_72' ? true : item.recommended, arguments: '' }));
      setExtra({ kind: 'patches', items });
      return;
    }
    notify(result?.profileLabel ? `Patched with ${result.profileLabel} compatibility profile` : 'Patched');
    setExtra(null);
  });
  const editPatch = (name, values) => setExtra(current => ({ ...current, items: current.items.map(item => {
    if (item.name === name) return { ...item, ...values };
    if (values.selected && acNexusPatches[name] && acNexusPatches[item.name]) return { ...item, selected: false };
    return item;
  }) }));
  const choosingPatches = extra?.kind === 'patches';
  const applyPatches = () => patch(extra.items.filter(item => item.selected).map(item => ({ name: item.name, arguments: item.arguments.trim() ? item.arguments.split(',').map(value => value.trim()) : [] })));
  const resetPatches = () => setExtra(current => ({ ...current, items: current.items.map(item => ({ ...item, selected: game.package === acNexusPackage && item.name === 'patch_ac_nexus_no_appsw_72' ? true : item.recommended, arguments: '' })) }));
  const loadExtra = kind => operate(async () => {
    const result = await call(kind, game.id);
    if (kind === 'permissions') { setExtra({ kind, ...result }); return; }
    setExtra({ kind, items: result });
  });
  const setPermission = async (name, granted) => {
    try { setExtra({ kind: 'permissions', ...await call('setPermission', game.id, name, granted) }); }
    catch (error) {
      try { setExtra({ kind: 'permissions', ...await call('permissions', game.id) }); } catch {}
      throw error;
    }
  };
  return <Dialog open onOpenChange={open => { if (!open) onClose(); }}>
    <DialogContent id="details" aria-describedby={undefined} onCloseAutoFocus={event => { event.preventDefault(); if (returnFocus.current?.isConnected) returnFocus.current.focus(); }} className="max-h-[85vh] gap-0 overflow-y-auto p-0 sm:max-w-[520px]">
      <div className="px-6 pt-6 pr-14"><DialogTitle className="leading-snug">{game.name}</DialogTitle>{game.version && <div className="mt-1 text-xs text-muted-foreground">{game.version}</div>}</div>
      {installed && !linux && <p className="mx-6 mt-3 text-xs text-muted-foreground">Play checks the version installed in Android.{game.apk && ' Patching checks the local APK separately.'}</p>}
      {linux && game.apk && <p className="mx-6 mt-3 text-xs text-muted-foreground" data-waydroid-hint>{frame ? (game.framePatched ? 'Installed for Lepton and added to your Steam library. Play installs the current APK first if it changed since the last install.' : 'Install patches the APK with OVRPort for the Steam Frame (with the launcher entry and AXRB’s OpenXR compatibility layer), copies it for Lepton and adds it to your Steam library.')
    : mac ? 'Plays in AXRB’s HLE runtime on this Mac; VR games stream to your headset through RinCast. Play installs the current APK into its container first if it changed since the last install.'
    : windows ? 'Runs on this PC in AXRB’s own runtime; VR games use the PC’s active OpenXR runtime. Play installs the current APK first if it changed since the last install.'
    : game.patched ? 'Plays in Waydroid. Play installs the current APK first if it changed since the last install.' : 'This APK is not patched with ovrport. Quest games that use VrApi need the patched APK; patch it from the game actions.'}</p>}
      {game.apk && game.compatibility?.status !== 'none' && game.compatibility && <div data-compatibility={game.compatibility.status} className="mx-6 mt-4 rounded-md border p-3 text-xs">
        {game.compatibility.status === 'matched' && <div className="mb-1 font-medium">APK compatibility profile: {game.compatibility.label}</div>}
        <p className="text-muted-foreground">{game.compatibility.summary}</p>
      </div>}
      <div className="space-y-5 p-6">
        {!choosingPatches && <Cover game={game} className="aspect-video" />}
        {/* While patches are being chosen, applying them is the action at hand:
            it takes the primary row instead of sitting below the whole list,
            and Play steps aside until the choice is applied or cancelled. */}
        <div className="flex items-center gap-2">
          {choosingPatches ? <>
            <Button disabled={busy || !extra.items.some(item => item.selected)} onClick={applyPatches}>Apply selected patches</Button>
            <Button variant="ghost" disabled={busy} onClick={() => setExtra(null)}>Cancel</Button>
            <div className="flex-1" />
            <Button size="sm" variant="outline" disabled={busy} onClick={resetPatches}>Reset to recommended</Button>
          </> : <>
          {activeJob ? <Button variant="secondary" onClick={() => { onClose(); setPage('downloads'); }}><Loader2 className="animate-spin" />{{ downloading: 'Downloading', installing: 'Installing', importing: 'Importing', uninstalling: 'Uninstalling' }[activeJob.status] || 'Queued'}</Button>
            : running ? <Button disabled={busy} onClick={() => operate(async () => { await call('stop'); notify('Closing game'); })}>Stop</Button>
            : installed ? <Button className="min-w-24" disabled={busy || Boolean(state.running)} onClick={() => operate(async () => { const result = await call('play', game.id); if (result?.profileLabel) notify(`Using ${result.profileLabel} compatibility profile`); else if (result?.compatibilityNotice) notify(result.compatibilityNotice); if (result?.notice) notify(result.notice); onClose(); })}>Play</Button>
            : game.apk && directOnly ? null
            : game.apk ? <Button disabled={busy} onClick={install}>Install</Button>
            : !local ? <Button disabled={busy} onClick={() => operate(() => call('add', game.id))}><Plus />Add to library</Button>
            : game.source !== 'meta' ? <Button disabled={busy} onClick={() => run('import', () => call('import'))}>Import APK</Button>
            : !state.signedIn ? <Button disabled={pending.has('account')} onClick={() => run('account', () => call('login'))}>Connect Meta</Button>
            : <Button disabled={busy} onClick={() => setChoosingDownload(true)}><Download />Download</Button>}
          {!activeJob && !running && game.apk && !linux && <Button variant={directOnly ? 'default' : 'outline'} data-direct-play disabled={busy || Boolean(state.running) || !(game.patched || game.compatibility?.directUnpatched)}
            title={game.patched ? 'Runs the patched APK on Windows without the Android emulator. Saves are kept separately from the emulator.'
              : game.compatibility?.directUnpatched ? 'Runs the store APK on Windows with its compatibility profile. Saves are kept separately from the emulator.'
              : 'Patch with ovrport first: direct mode runs the patched APK.'}
            onClick={() => operate(async () => { await call('play', game.id, 'direct'); notify('Started in direct mode'); onClose(); })}>Play in direct mode</Button>}
          <div className="flex-1" />
          {game.source === 'meta' && <IconButton label="View on Meta" onClick={() => operate(() => call('openStore', game.id))}><ExternalLink /></IconButton>}
          {local && <DropdownMenu><DropdownMenuTrigger asChild><Button variant="ghost" size="icon" aria-label="Game actions" title="Game actions"><MoreHorizontal /></Button></DropdownMenuTrigger>
            <DropdownMenuContent align="end">
              {game.apk && !linux && <DropdownMenuItem disabled={busy || Boolean(state.running) || Boolean(activeJob)} onSelect={() => operate(async () => { await call('play', game.id, 'quest-bridge'); notify('Quest Bridge experiment: separate saves; Android-only features do not apply'); onClose(); })}>Test with Quest Bridge (experimental)</DropdownMenuItem>}
              {game.source === 'meta' && <><DropdownMenuItem disabled={busy || !state.signedIn || Boolean(activeJob)} onSelect={() => setChoosingDownload(true)}>Versions and optional files</DropdownMenuItem><DropdownMenuItem disabled={busy || !state.signedIn} onSelect={() => loadExtra('dlc')}>Add-ons</DropdownMenuItem></>}
              {game.apk && <>{game.source === 'meta' && <DropdownMenuSeparator />}{!windows && <DropdownMenuItem disabled={busy} onSelect={() => patch()}>Patch with ovrport</DropdownMenuItem>}<DropdownMenuItem disabled={busy} onSelect={() => operate(async () => { await call('importAssets', game.id); notify('Install to apply content files'); })}>Add content files</DropdownMenuItem><DropdownMenuItem onSelect={() => operate(() => call('openFolder', game.id))}>Open folder</DropdownMenuItem>{installed && <DropdownMenuItem disabled={busy} onSelect={install}>Update installation</DropdownMenuItem>}</>}
              {!game.apk && game.source !== 'meta' && <DropdownMenuItem disabled={busy} onSelect={() => run('import', () => call('import'))}>Import APK</DropdownMenuItem>}
              {installed && !linux && <DropdownMenuItem disabled={busy} onSelect={() => loadExtra('permissions')}>Android permissions</DropdownMenuItem>}
              {installed && <><DropdownMenuSeparator /><DropdownMenuItem className="text-destructive" disabled={busy || Boolean(state.running) || Boolean(activeJob)} onSelect={() => operate(() => call('uninstall', game.id))}>Uninstall</DropdownMenuItem></>}
              {game.apk && game.source !== 'meta' && <><DropdownMenuSeparator /><DropdownMenuItem className="text-destructive" disabled={busy || Boolean(state.running) || Boolean(activeJob)} onSelect={() => operate(async () => {
                if (await call('removeImported', game.id)) { notify('Imported app deleted'); onClose(); }
              })}>Delete imported app</DropdownMenuItem></>}
            </DropdownMenuContent>
          </DropdownMenu>}
          </>}
        </div>
        {activeJob?.status === 'installing' ? <div role="status"><div className="break-words text-xs text-muted-foreground">{activeJob.stage}</div><InstallProgress job={activeJob} /></div>
          : pending.has(`game-${game.id}`) && <div role="status" className="flex items-center gap-2 text-xs text-muted-foreground"><Loader2 className="size-3 animate-spin" />Working…</div>}
        {windows && installed && !choosingPatches && <GameSettings game={game} state={state} busy={busy} operate={operate} />}
        {extra?.kind === 'patches' && <section data-patch-options className="space-y-3 border-t pt-4" aria-label="Patch options">
          <div className="text-sm font-medium">Patch options</div>
          <p className="text-xs text-muted-foreground">Recommended CLI patches are selected. Review optional patches before applying. Patching writes a separate APK. Install or update it afterward.</p>
          {extra.items.map(item => <div key={item.name} className="space-y-2">
            <label className="flex items-start gap-3 text-xs">
              <input type="checkbox" className="mt-0.5 size-4 shrink-0 accent-primary" checked={item.selected} disabled={busy} data-patch={item.name} onChange={e => editPatch(item.name, { selected: e.target.checked })} />
              <span><span className="block">{acNexusPatches[item.name]?.label || item.name.replace(/^patch_/, '').replaceAll('_', ' ')}{item.recommended ? ' (recommended)' : ''}</span>{acNexusPatches[item.name] && <span className="block text-muted-foreground">{acNexusPatches[item.name].detail}</span>}<code className="text-muted-foreground">{item.name}</code></span>
            </label>
            {item.selected && <details className="ml-7 text-xs text-muted-foreground"><summary className="cursor-pointer">Arguments (advanced)</summary><Input className="mt-2" aria-label={`Arguments for ${item.name}`} placeholder="Comma-separated arguments" value={item.arguments} disabled={busy} onChange={e => editPatch(item.name, { arguments: e.target.value })} /></details>}
          </div>)}
        </section>}
        {extra?.kind === 'permissions' && <div className="border-t pt-4">
          {extra.prompt && <p role="alert" className="mb-3 rounded-md bg-secondary p-3 text-xs">This Android device has a pending permission dialog, which may belong to another app. Relaunch the requesting app after changing its permissions.</p>}
          {extra.items.length ? <>
            <div className="mb-3 flex items-center justify-between gap-3">
              <p className="text-xs text-muted-foreground">Manage this game's runtime permissions for Android's main user. Relaunch the game after making changes.</p>
              <Button size="sm" variant="outline" disabled={busy || extra.items.every(p => p.granted)}
                onClick={() => operate(async () => {
                  for (const item of extra.items.filter(p => !p.granted)) await setPermission(item.name, true);
                  notify('Permissions allowed');
                })}>Allow all</Button>
            </div>
            {extra.items.map(item => <div key={item.name} className="flex items-center justify-between gap-3 py-2">
              <div className="min-w-0"><div className="text-sm">{item.label}</div><div className="mt-0.5 truncate text-xs text-muted-foreground" title={item.name}>{item.name}</div></div>
              <Button size="sm" variant={item.granted ? 'ghost' : 'outline'} disabled={busy} onClick={() => operate(() => setPermission(item.name, !item.granted))}>{item.granted ? 'Allowed' : 'Allow'}</Button>
            </div>)}
          </> : <p className="text-muted-foreground">This game asks for no permissions.</p>}
        </div>}
        {extra?.kind === 'dlc' && <div className="border-t pt-4">{extra.items.length ? <><p className="mb-3 text-xs text-muted-foreground">Install after downloading to apply add-ons.</p>{extra.items.map(dlc => <div key={dlc.id} className="flex items-center justify-between gap-3 py-2"><div className="min-w-0"><div className="text-sm">{dlc.name}</div><div className="mt-1 text-xs text-muted-foreground">{!dlc.owned ? 'Ownership not confirmed' : !dlc.fileCount ? 'No separate download' : bytes(dlc.bytes)}</div></div><Button size="sm" variant="outline" disabled={!dlc.owned || !dlc.fileCount || busy || Boolean(activeJob)} onClick={() => operate(async () => { await call('downloadDlc', game.id, dlc.id); onClose(); setPage('downloads'); })}>Download</Button></div>)}</> : <p className="text-muted-foreground">No downloadable add-ons</p>}</div>}
      </div>
    </DialogContent>
    {choosingDownload && <GameDownload game={game} busy={busy} onClose={() => setChoosingDownload(false)} onDownload={download} />}
  </Dialog>;
}
