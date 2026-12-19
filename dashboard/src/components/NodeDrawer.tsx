import { useEffect, useRef, useState, type FormEvent, type KeyboardEvent } from 'react';
import type { Api } from '../api/client';
import type { CommandResult, Experiment, Fault, Remediation } from '../api/types';
import { ago, clock, cx, isoToMs, secs } from '../lib/format';
import type { NodeView } from '../state/fleet';
import { useNodeSeries } from '../state/useMetrics';
import { Sparkline } from './Sparkline';

const USER_STORAGE = 'fleet_ssh_user';
const QUICK = ['uptime', 'df -h /', 'free -m', 'ps aux --sort=-%cpu | head -6', 'uname -a'];

// localStorage can throw (private mode, disabled storage): the user name is a convenience.
function readUser(): string {
  try {
    return localStorage.getItem(USER_STORAGE) ?? 'fleet';
  } catch {
    return 'fleet';
  }
}
function saveUser(user: string): void {
  try {
    localStorage.setItem(USER_STORAGE, user);
  } catch {
    // not persisted
  }
}

interface Line {
  id: number;
  kind: 'cmd' | 'out' | 'err' | 'meta';
  text: string;
}

interface Props {
  node: NodeView;
  api: Api;
  now: number;
  promUrl: string | undefined;
  faults: Fault[];
  canBreak: boolean;
  chaosBusy: boolean;
  remediations: Remediation[];
  experiments: Experiment[];
  onBreak: (fault: string, node: string) => void;
  onRemoved: (name: string) => void;
  onClose: () => void;
  notify: (text: string, tone?: 'ok' | 'bad') => void;
}

function Terminal({ node, api }: { node: NodeView; api: Api }) {
  const [user, setUser] = useState(() => readUser());
  const [cmd, setCmd] = useState('');
  const [lines, setLines] = useState<Line[]>([
    { id: 0, kind: 'meta', text: `Commands run over SSH as the user below, on ${node.name} only. Every one is audited.` },
  ]);
  const [busy, setBusy] = useState(false);
  const history = useRef<string[]>([]);
  const cursor = useRef(-1);
  const seq = useRef(1);
  const screen = useRef<HTMLDivElement>(null);

  useEffect(() => {
    screen.current?.scrollTo({ top: screen.current.scrollHeight });
  }, [lines]);

  const push = (kind: Line['kind'], text: string) =>
    setLines((ls) => [...ls, { id: seq.current++, kind, text }].slice(-300));

  async function run(command: string) {
    if (!command.trim() || busy) return;
    saveUser(user);
    history.current = [command, ...history.current.filter((c) => c !== command)].slice(0, 50);
    cursor.current = -1;
    push('cmd', `${user}@${node.name}:~$ ${command}`);
    setCmd('');
    setBusy(true);
    const started = performance.now();
    try {
      const r: CommandResult = await api.command(node.name, user, command);
      if (r.stdout) push('out', r.stdout.replace(/\n$/, ''));
      if (r.stderr) push('err', r.stderr.replace(/\n$/, ''));
      if (!r.ok && r.error) push('err', r.error);
      const ms = Math.round(performance.now() - started);
      push('meta', `exit ${r.exit_status}${r.truncated ? ' · output truncated' : ''} · ${ms} ms`);
    } catch (e) {
      push('err', (e as Error).message);
    } finally {
      setBusy(false);
    }
  }

  function onSubmit(e: FormEvent) {
    e.preventDefault();
    void run(cmd);
  }

  function onKey(e: KeyboardEvent<HTMLInputElement>) {
    if (e.key === 'ArrowUp' || e.key === 'ArrowDown') {
      e.preventDefault();
      const h = history.current;
      if (!h.length) return;
      cursor.current = e.key === 'ArrowUp' ? Math.min(cursor.current + 1, h.length - 1) : Math.max(cursor.current - 1, -1);
      setCmd(cursor.current < 0 ? '' : h[cursor.current] ?? '');
    }
  }

  return (
    <div className="term">
      <div className="term-screen" ref={screen}>
        {lines.map((l) => <pre key={l.id} className={`term-line term-line--${l.kind}`}>{l.text}</pre>)}
        {busy && <pre className="term-line term-line--meta term-busy">running…</pre>}
      </div>
      <form className="term-input" onSubmit={onSubmit}>
        <input className="term-user" value={user} onChange={(e) => setUser(e.target.value)} aria-label="SSH user" spellCheck={false} />
        <span className="term-at">@{node.name}:~$</span>
        <input className="term-cmd" value={cmd} onChange={(e) => setCmd(e.target.value)} onKeyDown={onKey}
               placeholder="type a command, ↑ for history" aria-label="Command" spellCheck={false} autoComplete="off" />
        {/* Two text fields: without a submit button, Enter would not submit the form. */}
        <button type="submit" hidden aria-hidden tabIndex={-1} />
      </form>
      <div className="chips">
        {QUICK.map((q) => (
          <button key={q} className="chip" disabled={busy} onClick={() => void run(q)}>{q}</button>
        ))}
      </div>
    </div>
  );
}

export function NodeDrawer(p: Props) {
  const n = p.node;
  const endpoint = `${n.ip}:${n.port}`;
  const series = useNodeSeries(p.promUrl, endpoint);
  const [confirmRemove, setConfirmRemove] = useState(false);
  const history = [
    ...p.remediations.map((r) => ({ at: isoToMs(r.created_at) ?? 0, key: r.id, r })),
    ...p.experiments.map((e) => ({ at: isoToMs(e.created_at) ?? 0, key: e.id, e })),
  ].sort((a, b) => b.at - a.at).slice(0, 10);

  async function remove() {
    try {
      await p.api.removeNode(n.name);
      p.notify(`${n.name} removed from the fleet`);
      p.onRemoved(n.name);
    } catch (e) {
      p.notify(`Remove failed: ${(e as Error).message}`, 'bad');
    }
  }

  return (
    <aside className="drawer" role="dialog" aria-label={`Node ${n.name}`}>
      <header className="drawer-head">
        <div>
          <div className="drawer-title">
            <i className={`dot dot--${n.status === 'UP' ? 'up' : 'down'}`} />
            {n.name}
            <span className={cx('state', n.status === 'UP' ? 'state--succeeded' : 'state--failed')}>{n.status}</span>
          </div>
          <div className="drawer-sub mono">{endpoint} · {n.status.toLowerCase()} for {ago(n.since, p.now)}</div>
        </div>
        <button className="btn btn--ghost" onClick={p.onClose} aria-label="Close">✕</button>
      </header>

      <div className="drawer-body">
        <section>
          <h3>Metrics <span className="dim">last 15 min, from Prometheus</span></h3>
          {series === 'error' ? (
            <p className="muted">Prometheus isn't reachable from this browser{p.promUrl ? ` at ${p.promUrl}` : ''}.</p>
          ) : (
            <div className="sparks">
              <Sparkline label="CPU" values={series?.cpu ?? []} tone="cyan" />
              <Sparkline label="Memory" values={series?.mem ?? []} tone="violet" />
            </div>
          )}
        </section>

        <section>
          <h3>Terminal</h3>
          <Terminal key={n.name} node={n} api={p.api} />
        </section>

        {p.canBreak && p.faults.length > 0 && (
          <section>
            <h3>Break it <span className="dim">and watch it heal</span></h3>
            <div className="chips">
              {p.faults.map((f) => (
                <button key={f.name} className="chip chip--chaos" disabled={p.chaosBusy || n.status !== 'UP'}
                        onClick={() => p.onBreak(f.name, n.name)} title={f.description}>
                  ⚡ {f.name}
                </button>
              ))}
            </div>
          </section>
        )}

        <section>
          <h3>History</h3>
          {history.length === 0 ? <p className="muted">Nothing has happened to this node yet.</p> : (
            <ul className="history">
              {history.map((h) => (
                <li key={h.key}>
                  <span className="mono dim">{h.at ? clock(h.at) : ''}</span>
                  {'r' in h && h.r ? (
                    <>
                      <span className={cx('state', `state--${h.r.state}`)}>{h.r.state.replace('_', ' ')}</span>
                      <span>{h.r.runbook}</span>
                      {h.r.recovery_seconds != null && <span className="ok">healed {secs(h.r.recovery_seconds)}</span>}
                    </>
                  ) : 'e' in h && h.e ? (
                    <>
                      <span className={cx('state', `state--${h.e.state}`)}>{h.e.state}</span>
                      <span>⚡ {h.e.fault}</span>
                      <span className="dim truncate" title={h.e.verdict}>{h.e.verdict}</span>
                    </>
                  ) : null}
                </li>
              ))}
            </ul>
          )}
        </section>

        <section className="danger-zone">
          {confirmRemove ? (
            <div className="confirm">
              <span>Remove {n.name} from the fleet? Monitoring and self-healing stop for it.</span>
              <button className="btn btn--sm btn--bad" onClick={() => void remove()}>Remove</button>
              <button className="btn btn--sm btn--ghost" onClick={() => setConfirmRemove(false)}>Cancel</button>
            </div>
          ) : (
            <button className="btn btn--sm btn--ghost" onClick={() => setConfirmRemove(true)}>Remove from fleet…</button>
          )}
        </section>
      </div>
    </aside>
  );
}
