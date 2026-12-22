import { useEffect, useRef, useState } from 'react';
import { ArrowLeft, ChevronRight, Download, Loader2 } from 'lucide-react';
import { Button } from '@/components/ui/button';
import { Dialog, DialogContent, DialogDescription, DialogHeader, DialogTitle } from '@/components/ui/dialog';
import { call } from './common';

// Optional files range from a few KB (manifests) to several GB (voice-overs).
const size = n => n >= 1024 ** 3 ? `${(n / 1024 ** 3).toFixed(1)} GB` : n >= 1024 ** 2 ? `${(n / 1024 ** 2).toFixed(0)} MB` : `${Math.max(1, Math.round(n / 1024))} KB`;
// Meta's device codenames.
const deviceNames = { MONTEREY: 'Quest', HOLLYWOOD: 'Quest 2', SEACLIFF: 'Quest Pro', EUREKA: 'Quest 3', PANTHER: 'Quest 3S', FUTURE_DEVICES: 'Future devices' };
const deviceName = code => deviceNames[code] || code.toLowerCase().replaceAll('_', ' ');
const page = 25;

function Devices({ devices }) {
  if (devices === undefined) return <span className="text-xs text-muted-foreground">Loading devices…</span>;
  if (devices === null) return <span className="text-xs text-muted-foreground">Devices unavailable</span>;
  if (!devices.length) return <span className="text-xs text-muted-foreground">Not tagged for specific devices</span>;
  return <span className="flex flex-wrap gap-1" data-devices>{devices.map(code => <span key={code} title={code} className="rounded bg-secondary px-1.5 py-0.5 text-[11px]">{deviceName(code)}</span>)}</span>;
}

// Chooses the version of a Meta game (with the devices each is tagged for) and
// then the files Meta does not mark as required (language packs, extra
// voice-overs), and starts the download.
export function GameDownload({ game, busy, onClose, onDownload }) {
  const [builds, setBuilds] = useState(null);
  const [unreleased, setUnreleased] = useState(false);
  const [shown, setShown] = useState(page);
  const [devices, setDevices] = useState({});
  const [build, setBuild] = useState(null);
  const [options, setOptions] = useState(null);
  const [selected, setSelected] = useState(new Set());
  const [error, setError] = useState('');
  const latest = useRef(null);
  useEffect(() => {
    let current = true;
    call('builds', game.id).then(items => { if (current) setBuilds(items); })
      .catch(e => { if (current) { setBuilds([]); setError(e.message); } });
    return () => { current = false; };
  }, [game.id]);
  // Most uploads were never released; the current release is always listed.
  const listed = (builds || []).filter(b => unreleased || b.current || b.channels.length);
  const visible = listed.slice(0, shown);
  // Meta answers one version at a time in about two seconds; four lanes show
  // each version's devices as soon as they arrive. Each version is asked once.
  const requested = useRef(new Set()), mounted = useRef(true);
  useEffect(() => { mounted.current = true; return () => { mounted.current = false; }; }, []);
  const missing = visible.filter(b => !requested.current.has(b.id)).map(b => b.id).join(',');
  useEffect(() => {
    if (!missing) return;
    const queue = missing.split(',');
    for (const id of queue) requested.current.add(id);
    const lane = async () => {
      for (let id; mounted.current && (id = queue.shift());) {
        try { const tags = await call('buildDevices', game.id, [id]); if (mounted.current) setDevices(previous => ({ ...previous, ...tags })); }
        catch { if (mounted.current) setDevices(previous => ({ ...previous, [id]: null })); }
      }
    };
    for (let i = 0; i < 4; i++) lane();
  }, [game.id, missing]);
  const choose = next => {
    setBuild(next); setOptions(null); setError('');
    latest.current = next.id;
    call('downloadOptions', game.id, next.id).then(result => {
      if (latest.current !== next.id) return;
      // Keep the files chosen for another version where this one has them too.
      setSelected(previous => {
        const names = new Set(options?.optional.filter(f => previous.has(f.id)).map(f => f.name));
        return new Set(result.optional.filter(f => names.has(f.name)).map(f => f.id));
      });
      setOptions(result);
    }).catch(e => { if (latest.current === next.id) setError(e.message); });
  };
  const optional = options?.optional || [];
  const chosen = optional.filter(f => selected.has(f.id));
  const total = (options?.bytes || 0) + chosen.reduce((n, f) => n + f.size, 0);
  const toggle = (id, on) => setSelected(previous => { const next = new Set(previous); if (on) next.add(id); else next.delete(id); return next; });
  const hidden = (builds || []).length - listed.length;
  return <Dialog open onOpenChange={open => { if (!open) onClose(); }}>
    <DialogContent data-download-dialog data-step={build ? 'files' : 'version'} className="max-h-[85vh] overflow-y-auto sm:max-w-[560px]">
      {!build ? <>
        <DialogHeader><DialogTitle>Download {game.name}</DialogTitle>
          <DialogDescription>Choose a version. Each lists the devices Meta delivers it to.</DialogDescription></DialogHeader>
        {builds === null ? <div role="status" className="flex items-center gap-2 text-xs text-muted-foreground"><Loader2 className="size-3 animate-spin" />Loading versions…</div>
          : builds.length ? <>
            <ul className="-mx-2 max-h-[55vh] overflow-y-auto" aria-label="Versions">{visible.map(b => <li key={b.id}>
              <button type="button" data-build={b.id} disabled={busy} onClick={() => choose(b)} className="flex w-full items-center gap-3 rounded-md px-2 py-2.5 text-left hover:bg-secondary disabled:opacity-50">
                <span className="min-w-0 flex-1 space-y-1">
                  <span className="flex flex-wrap items-baseline gap-x-2">
                    <span className="text-sm font-medium">{b.version || b.code}</span>
                    {b.code != null && b.version && <span className="text-xs text-muted-foreground">({b.code})</span>}
                    {b.current && <span className="text-xs text-primary">Current</span>}
                    {!b.current && !b.channels.length && <span className="text-xs text-muted-foreground">Never released</span>}
                    {b.created && <span className="text-xs text-muted-foreground">{new Date(b.created * 1000).toLocaleDateString()}</span>}
                  </span>
                  <Devices devices={devices[b.id]} />
                </span>
                <ChevronRight className="size-4 shrink-0 text-muted-foreground" />
              </button>
            </li>)}</ul>
            <div className="flex items-center justify-between gap-2">
              {(hidden > 0 || unreleased) ? <label className="flex items-center gap-2 text-xs text-muted-foreground"><input type="checkbox" className="accent-primary" data-show-unreleased checked={unreleased} onChange={e => { setUnreleased(e.target.checked); setShown(page); }} />
                Show uploads that were never released{unreleased ? '' : ` (${hidden})`}</label> : <span />}
              {listed.length > shown && <Button variant="ghost" size="sm" onClick={() => setShown(n => n + page)}>Show more</Button>}
            </div>
          </> : <p className="text-xs text-muted-foreground">No versions available.</p>}
      </> : <>
        <DialogHeader><DialogTitle>Download {game.name}</DialogTitle>
          <DialogDescription>Required files are always downloaded. Choose any optional files you want.</DialogDescription></DialogHeader>
        <div className="flex items-start gap-3 rounded-md border p-3" data-chosen-build={build.id}>
          <div className="min-w-0 flex-1 space-y-1">
            <div className="text-sm font-medium">{build.version || build.code}{build.current ? <span className="ml-2 text-xs font-normal text-primary">Current</span> : null}</div>
            <Devices devices={devices[build.id]} />
          </div>
          <Button variant="outline" size="sm" disabled={busy} onClick={() => { latest.current = null; setBuild(null); setError(''); }}><ArrowLeft />Versions</Button>
        </div>
        {!options && !error && <div role="status" className="flex items-center gap-2 text-xs text-muted-foreground"><Loader2 className="size-3 animate-spin" />Checking files…</div>}
        {options && <>
          <div className="text-xs text-muted-foreground" data-required-files>Required: {options.files} {options.files === 1 ? 'file' : 'files'}, {size(options.bytes)}</div>
          <section className="space-y-2" aria-label="Optional files">
            <div className="flex items-center justify-between">
              <div className="text-sm font-medium">Optional files</div>
              {optional.length > 1 && <Button variant="ghost" size="sm" disabled={busy} onClick={() => setSelected(chosen.length === optional.length ? new Set() : new Set(optional.map(f => f.id)))}>{chosen.length === optional.length ? 'Clear selection' : 'Select all'}</Button>}
            </div>
            {optional.length ? <div className="max-h-72 overflow-y-auto">{optional.map(file => <label key={file.id} className="flex cursor-pointer items-center gap-3 rounded-md px-2 py-2 hover:bg-secondary">
              <input type="checkbox" className="size-4 shrink-0 accent-primary" data-optional-file={file.id} checked={selected.has(file.id)} disabled={busy} onChange={e => toggle(file.id, e.target.checked)} />
              <span className="min-w-0 flex-1"><span className="block truncate text-sm" title={file.name}>{file.name}</span>{file.type === 'language' && <span className="block text-xs text-muted-foreground">Language pack</span>}</span>
              <span className="shrink-0 text-xs tabular-nums text-muted-foreground">{size(file.size)}</span>
            </label>)}</div>
              : <p className="text-xs text-muted-foreground">This version has no optional files.</p>}
          </section>
        </>}
      </>}
      {error && <p role="alert" className="text-xs text-destructive">{error}</p>}
      <div className="flex items-center justify-end gap-2">
        {build && options && <span className="mr-auto text-xs tabular-nums text-muted-foreground">Total {size(total)}</span>}
        <Button variant="outline" onClick={onClose}>Cancel</Button>
        {build && <Button disabled={busy || !options} onClick={() => onDownload(build.id, chosen.map(f => f.id))}><Download />Download</Button>}
      </div>
    </DialogContent>
  </Dialog>;
}
