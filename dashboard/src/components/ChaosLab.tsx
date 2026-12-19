import type { Experiment, Fault } from '../api/types';
import { cx, isoToMs, secs } from '../lib/format';
import type { ChaosView } from '../state/fleet';

// Steps of an experiment, recognised from its timeline. A real sequence, so
// it is drawn as one.
const STEPS: { key: string; label: string; match: (w: string) => boolean }[] = [
  { key: 'steady', label: 'Checked healthy', match: (w) => w.startsWith('steady state') },
  { key: 'inject', label: 'Fault injected', match: (w) => w.startsWith('injected') },
  { key: 'detect', label: 'Failure detected', match: (w) => w.startsWith('detected') },
  { key: 'fix', label: 'Runbook ran', match: (w) => w.startsWith('remediation') },
  { key: 'healthy', label: 'Healthy again', match: (w) => w.includes('healthy again') || w.startsWith('stayed healthy') },
  { key: 'revert', label: 'Fault removed', match: (w) => w.startsWith('reverted') },
];

const expectation = (f: Pick<Fault, 'hypothesis' | 'within_seconds' | 'duration_seconds'>) =>
  f.hypothesis === 'heals'
    ? `Expected: the fleet fixes it within ${f.within_seconds}s.`
    : `Expected: the node stays healthy for ${f.duration_seconds}s.`;

const RESULT: Record<Experiment['state'], { label: string; tone: string }> = {
  pending: { label: 'Waiting', tone: '' },
  running: { label: 'Running', tone: 'chaos' },
  passed: { label: 'Held', tone: 'ok' },
  failed: { label: 'Broke', tone: 'bad' },
  aborted: { label: 'Stopped', tone: 'warn' },
};

function Live({ e, fault, now, onSelectNode }: {
  e: Experiment;
  fault: Fault | undefined;
  now: number;
  onSelectNode: (name: string) => void;
}) {
  const steps = e.hypothesis === 'stays-healthy' ? STEPS.filter((s) => s.key !== 'detect' && s.key !== 'fix') : STEPS;
  const done = steps.map((s) => e.timeline.some((t) => s.match(t.what)));
  const next = done.indexOf(false);
  const start = isoToMs(e.started_at);
  const limit = fault ? (e.hypothesis === 'heals' ? fault.within_seconds : fault.duration_seconds) : null;
  const elapsed = start ? Math.max(0, (now - start) / 1000) : null;

  return (
    <div className="experiment" aria-live="polite">
      <div className="experiment-top">
        <b>{e.fault}</b>
        <span className="muted">on</span>
        {e.node ? <button className="link" onClick={() => onSelectNode(e.node!)}>{e.node}</button> : <span className="muted">a healthy node</span>}
        <span className="spacer" />
        <span className="dim">{e.id}</span>
      </div>
      <ol className="steps">
        {steps.map((s, i) => (
          <li key={s.key} className={cx(done[i] && 'done', i === next && 'now')}>{s.label}</li>
        ))}
      </ol>
      {elapsed != null && limit != null && (
        <div className="window">
          <span>{secs(elapsed)} in</span>
          <span>{e.hypothesis === 'heals' ? `Must be fixed within ${limit}s` : `Must stay healthy for ${limit}s`}</span>
        </div>
      )}
      <ol className="log-lines">
        {e.timeline.slice(-4).map((t, i) => (
          <li key={i}><span>+{t.at.toFixed(1)}s</span>{t.what}</li>
        ))}
      </ol>
    </div>
  );
}

interface Props {
  chaos: ChaosView;
  experiments: Experiment[];      // newest first
  current: Experiment | undefined;
  now: number;
  onRun: (fault: string) => void;
  onSelectNode: (name: string) => void;
}

export function ChaosLab(p: Props) {
  if (!p.chaos.enabled) {
    return (
      <p className="empty">
        Chaos experiments are turned off. Start the controller with <code>FLEET_CHAOS=1</code> and an experiments file
        to break nodes on purpose and check that the fleet recovers. The Docker demo has them on.
      </p>
    );
  }
  const busy = p.chaos.busy;
  const g = p.chaos.gameday;
  const recent = p.experiments.filter((e) => e.state !== 'pending' && e.state !== 'running').slice(0, 6);
  const faultOf = (name: string) => p.chaos.faults.find((f) => f.name === name);

  return (
    <>
      <table className="faults">
        <tbody>
          {p.chaos.faults.map((f) => (
            <tr key={f.name}>
              <td className="fault-name">{f.name}</td>
              <td>
                <div className="fault-desc">{f.description}</div>
                <div className="fault-expect">{expectation(f)}</div>
              </td>
              <td className="run">
                <button className="btn btn--sm" disabled={busy} onClick={() => p.onRun(f.name)}>Run</button>
              </td>
            </tr>
          ))}
        </tbody>
      </table>

      {p.current && <Live e={p.current} fault={faultOf(p.current.fault)} now={p.now} onSelectNode={p.onSelectNode} />}

      {g && (
        <p className="gameday">
          {g.finished ? (
            <>
              Game day {g.id}: <b className={g.failed + g.aborted ? 'bad' : 'ok'}>{g.passed} of {g.experiments.length} held</b>
              {g.avg_heal_seconds > 0 && <span className="muted">, average recovery {secs(g.avg_heal_seconds)}</span>}.
            </>
          ) : (
            <>Game day {g.id} is running: {g.experiments.length} experiments, one after another.</>
          )}
        </p>
      )}

      {recent.length > 0 && (
        <table className="results">
          <thead>
            <tr><th>Experiment</th><th>Node</th><th>Result</th><th>What happened</th></tr>
          </thead>
          <tbody>
            {recent.map((e) => (
              <tr key={e.id}>
                <td className="mono">{e.fault}</td>
                <td>{e.node ? <button className="link" onClick={() => p.onSelectNode(e.node!)}>{e.node}</button> : '–'}</td>
                <td><span className={`badge badge--${RESULT[e.state].tone}`}>{RESULT[e.state].label}</span></td>
                <td className="verdict">{e.verdict}</td>
              </tr>
            ))}
          </tbody>
        </table>
      )}
    </>
  );
}
