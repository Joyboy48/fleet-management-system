import type { Experiment, Fault } from '../api/types';
import { cx, isoToMs, secs } from '../lib/format';
import type { ChaosView } from '../state/fleet';

// The experiment's progress, from its timeline.
const STEPS: { key: string; label: string; match: (w: string) => boolean }[] = [
  { key: 'steady', label: 'Steady state', match: (w) => w.startsWith('steady state') },
  { key: 'inject', label: 'Injected', match: (w) => w.startsWith('injected') },
  { key: 'detect', label: 'Detected', match: (w) => w.startsWith('detected') },
  { key: 'fix', label: 'Fixing', match: (w) => w.startsWith('remediation') },
  { key: 'healthy', label: 'Healthy', match: (w) => w.includes('healthy again') || w.startsWith('stayed healthy') },
  { key: 'revert', label: 'Reverted', match: (w) => w.startsWith('reverted') },
];

function Stepper({ e }: { e: Experiment }) {
  const reached = STEPS.map((s) => e.timeline.some((t) => s.match(t.what)));
  const steps = e.hypothesis === 'stays-healthy' ? STEPS.filter((s) => s.key !== 'detect' && s.key !== 'fix') : STEPS;
  return (
    <ol className="stepper">
      {steps.map((s) => {
        const done = reached[STEPS.indexOf(s)];
        return (
          <li key={s.key} className={cx('step', done && 'step--done')}>
            <i />
            <span>{s.label}</span>
          </li>
        );
      })}
    </ol>
  );
}

function Countdown({ e, fault, now }: { e: Experiment; fault: Fault | undefined; now: number }) {
  const start = isoToMs(e.started_at);
  if (!start || !fault) return null;
  // The clock starts at injection; give it the whole window.
  const elapsed = (now - start) / 1000;
  const limit = e.hypothesis === 'heals' ? fault.within_seconds : fault.duration_seconds;
  const frac = Math.min(1, elapsed / Math.max(limit, 1));
  return (
    <div className="countdown">
      <div className="countdown-bar"><i style={{ width: `${(frac * 100).toFixed(1)}%` }} /></div>
      <div className="countdown-label">
        <span>{secs(elapsed)}</span>
        <span className="dim">{e.hypothesis === 'heals' ? `must heal within ${limit}s` : `must stay healthy for ${limit}s`}</span>
      </div>
    </div>
  );
}

interface Props {
  chaos: ChaosView;
  experiments: Experiment[];      // newest first
  current: Experiment | undefined;
  now: number;
  onRun: (fault: string) => void;
  onGameday: () => void;
  onAbort: () => void;
  onSelectNode: (name: string) => void;
}

export function ChaosLab(p: Props) {
  if (!p.chaos.enabled) {
    return (
      <section className="panel chaos chaos--off">
        <header className="panel-head"><h2>Chaos Lab</h2><span className="tag">disabled</span></header>
        <p className="muted">
          Chaos mode is off. Start the controller with <code>FLEET_CHAOS=1</code> and an experiments file to break
          nodes on purpose and test whether the fleet heals. The compose demo has it on.
        </p>
      </section>
    );
  }
  const busy = p.chaos.busy;
  const g = p.chaos.gameday;
  const recent = p.experiments.filter((e) => e.state !== 'pending' && e.state !== 'running').slice(0, 6);
  const faultOf = (name: string) => p.chaos.faults.find((f) => f.name === name);

  return (
    <section className={cx('panel', 'chaos', busy && 'chaos--busy')}>
      <header className="panel-head">
        <h2>Chaos Lab</h2>
        <span className={cx('tag', busy ? 'tag--chaos' : 'tag--ok')}>{busy ? 'experiment running' : 'armed'}</span>
      </header>

      <div className="chaos-actions">
        <button className="btn btn--gameday" disabled={busy} onClick={p.onGameday}>
          <span className="btn-big">▶ Run game day</span>
          <span className="btn-small">every fault, each on a different node, scored</span>
        </button>
        <button className={cx('btn', 'btn--abort', busy && 'btn--abort-live')} disabled={!busy} onClick={p.onAbort}>
          ■ ABORT
        </button>
      </div>

      <div className="faults">
        {p.chaos.faults.map((f) => (
          <button key={f.name} className="fault" disabled={busy} onClick={() => p.onRun(f.name)} title={f.description}>
            <span className="fault-name">⚡ {f.name}</span>
            <span className="fault-desc">{f.description}</span>
            <span className={cx('fault-hyp', f.hypothesis === 'heals' ? 'fault-hyp--heal' : 'fault-hyp--steady')}>
              {f.hypothesis === 'heals' ? `heals ≤ ${f.within_seconds}s` : `stays healthy ${f.duration_seconds}s`}
            </span>
          </button>
        ))}
      </div>

      {p.current && (
        <div className="experiment-live">
          <div className="experiment-head">
            <span className="mono">{p.current.id}</span>
            <b>{p.current.fault}</b>
            <span className="dim">→</span>
            {p.current.node ? (
              <button className="link-btn" onClick={() => p.onSelectNode(p.current!.node!)}>{p.current.node}</button>
            ) : <span className="dim">picking a target…</span>}
            <span className={cx('state', `state--${p.current.state}`)}>{p.current.state}</span>
          </div>
          <Stepper e={p.current} />
          <Countdown e={p.current} fault={faultOf(p.current.fault)} now={p.now} />
          <ol className="timeline">
            {p.current.timeline.slice(-5).map((t, i) => (
              <li key={i}><span className="mono dim">+{t.at.toFixed(1)}s</span> {t.what}</li>
            ))}
          </ol>
        </div>
      )}

      {g && (
        <div className="scorecard">
          <div className="scorecard-title">
            Game day <span className="mono">{g.id}</span> {g.finished ? '' : <span className="dim">in progress</span>}
          </div>
          <div className="scorecard-row">
            <div><b className="ok">{g.passed}</b><span>passed</span></div>
            <div><b className={g.failed ? 'bad' : 'dim'}>{g.failed}</b><span>failed</span></div>
            <div><b className={g.aborted ? 'warn' : 'dim'}>{g.aborted}</b><span>aborted</span></div>
            <div><b>{g.avg_heal_seconds > 0 ? secs(g.avg_heal_seconds) : '—'}</b><span>avg heal</span></div>
          </div>
        </div>
      )}

      {recent.length > 0 && (
        <ul className="results">
          {recent.map((e) => (
            <li key={e.id}>
              <span className={cx('state', `state--${e.state}`)}>{e.state}</span>
              <span className="mono dim">{e.id}</span>
              <b>{e.fault}</b>
              {e.node && <span className="dim">→ {e.node}</span>}
              <span className="results-verdict" title={e.verdict}>{e.verdict}</span>
            </li>
          ))}
        </ul>
      )}
    </section>
  );
}
