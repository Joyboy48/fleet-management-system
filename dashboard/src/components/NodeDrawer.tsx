import { useEffect, useRef, useState, type FormEvent, type KeyboardEvent } from 'react';
import type { Api } from '../api/client';
import type { CommandResult, Experiment, Fault, Remediation } from '../api/types';
import { ago, clock, isoToMs, secs } from '../lib/format';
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
    { id: 0, kind: 'meta', text: `Commands run on ${node.name} over SSH, as the user on the left.` },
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
      push('meta', `Exited with ${r.exit_status} after ${ms} ms${r.truncated ? ', output truncated' : ''}`);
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
    <>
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
    </div>
    <div className="quick" aria-label="Common commands">
      {QUICK.map((q) => (
        <button key={q} disabled={busy} onClick={() => void run(q)}>{q}</button>
      ))}
    </div>
    </>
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
      p.notify(`Removed ${n.name}`);
      p.onRemoved(n.name);
    } catch (e) {
      p.notify(`Remove failed: ${(e as Error).message}`, 'bad');
    }
  }

  const statusText = n.status === 'UP' ? 'Healthy' : n.status === 'DOWN' ? 'Down' : 'Checking';
  return (
    <aside className="drawer" role="dialog" aria-label={`Node ${n.name}`}>
      <header className="drawer-head">
        <div>
          <h2>{n.name}</h2>
          <p>
            <span className={n.status === 'UP' ? 'ok' : n.status === 'DOWN' ? 'bad' : ''}>{statusText}</span> for {ago(n.since, p.now)}, at <span className="mono">{endpoint}</span>
          </p>
        </div>
        <span className="spacer" />
        <button className="btn btn--quiet" onClick={p.onClose}>Close</button>
      </header>

      <div className="drawer-body">
        <section>
          <h3>Load <span>over the last 15 minutes</span></h3>
          {series === 'error' ? (
            <p className="muted">Can't reach Prometheus from this browser{p.promUrl ? ` at ${p.promUrl}` : ''}, so there are no charts.</p>
          ) : (
            <div className="sparks">
              <Sparkline label="CPU" values={series?.cpu ?? []} />
              <Sparkline label="Memory" values={series?.mem ?? []} />
            </div>
          )}
        </section>

        <section>
          <h3>Terminal <span>runs over SSH, and every command is audited</span></h3>
          <Terminal key={n.name} node={n} api={p.api} />
        </section>

        {p.canBreak && p.faults.length > 0 && (
          <section>
            <h3>Break this node <span>to check that it recovers</span></h3>
            <div className="quick">
              {p.faults.map((f) => (
                <button key={f.name} disabled={p.chaosBusy || n.status !== 'UP'}
                        onClick={() => p.onBreak(f.name, n.name)} title={f.description}>
                  {f.name}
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
                  <time>{h.at ? clock(h.at) : ''}</time>
                  {'r' in h && h.r ? (
                    <>
                      <span>{h.r.runbook}</span>
                      <span className="grow">{h.r.state.replace('_', ' ')}</span>
                      {h.r.recovery_seconds != null && (h.r.state === 'succeeded'
                        ? <span className="ok">recovered in {secs(h.r.recovery_seconds)}</span>
                        : <span className="muted">came back on its own</span>)}
                    </>
                  ) : 'e' in h && h.e ? (
                    <>
                      <span className="mono">{h.e.fault}</span>
                      <span className="grow" title={h.e.verdict}>{h.e.verdict || h.e.state}</span>
                    </>
                  ) : null}
                </li>
              ))}
            </ul>
          )}
        </section>

        <section className="remove">
          {confirmRemove ? (
            <div className="confirm">
              <span>Remove {n.name}? It stops being monitored and fixed.</span>
              <button className="btn btn--sm btn--stop" onClick={() => void remove()}>Remove {n.name}</button>
              <button className="btn btn--sm" onClick={() => setConfirmRemove(false)}>Keep it</button>
            </div>
          ) : (
            <button className="btn btn--sm btn--quiet" onClick={() => setConfirmRemove(true)}>Remove from the fleet</button>
          )}
        </section>
      </div>
    </aside>
  );
}