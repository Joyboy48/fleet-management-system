import { memo } from 'react';
import type { Experiment, Remediation } from '../api/types';
import { ago, cx, pct } from '../lib/format';
import type { Fx, NodeView } from '../state/fleet';
import type { MetricsByEndpoint, NodeMetrics } from '../state/useMetrics';

// The fleet as a server rack: one 1U faceplate per node, top to bottom in
// name order, blank panels below. The status LED flashes on every health
// probe; the faceplate shows what is happening to the node right now.

interface Props {
  nodes: NodeView[];
  healing: Record<string, Remediation>;
  chaos: Record<string, Experiment>;
  fx: Fx[];
  probeSeq: number;
  metrics: MetricsByEndpoint;
  selected: string | null;
  now: number;
  onSelect: (name: string) => void;
  onRegister: () => void;
}

const MIN_UNITS = 8;

function Meter({ label, value }: { label: string; value: number | undefined }) {
  const v = value == null || !Number.isFinite(value) ? null : Math.max(0, Math.min(100, value));
  return (
    <div className="meter">
      <span>{label}</span>
      <span className="meter-bar"><i className={cx(v != null && v >= 85 && 'hot')} style={{ width: `${v ?? 0}%` }} /></span>
      <b>{pct(value)}</b>
    </div>
  );
}

// The latest step of an experiment, in a few words.
function chaosStep(e: Experiment): string {
  const w = e.timeline.at(-1)?.what ?? '';
  if (w.startsWith('injected')) return 'Fault injected';
  if (w.startsWith('detected')) return 'Failure detected';
  if (w.startsWith('remediation')) return w.includes(': succeeded') ? 'Runbook finished' : 'Runbook running';
  if (w.includes('healthy again')) return 'Healthy again';
  if (w.startsWith('reverted')) return 'Fault removed';
  if (w.includes('failed its health check')) return 'Went down';
  return 'Starting';
}

function status(n: NodeView, now: number, healing?: Remediation, chaos?: Experiment, recovered?: Fx) {
  if (chaos) {
    return { title: `Chaos: ${chaos.fault}`, detail: chaosStep(chaos) };
  }
  if (healing) return { title: 'Being fixed', detail: healing.runbook };
  if (recovered && n.status === 'UP') return { title: 'Recovered', detail: `in ${recovered.label ?? ''}` };
  if (n.status === 'DOWN') return { title: 'Down', detail: `for ${ago(n.since, now)}` };
  if (n.status === 'UP') return { title: 'Healthy', detail: `for ${ago(n.since, now)}` };
  return { title: 'Checking', detail: 'waiting for the first probe' };
}

function Plate(p: {
  node: NodeView;
  m: NodeMetrics | undefined;
  healing?: Remediation;
  chaos?: Experiment;
  recovered?: Fx;
  probeSeq: number;
  selected: boolean;
  now: number;
  onSelect: (name: string) => void;
}) {
  const n = p.node;
  const s = status(n, p.now, p.healing, p.chaos, p.recovered);
  return (
    <button
      className={cx(
        'plate',
        n.status === 'UP' && 'plate--up',
        n.status === 'DOWN' && 'plate--down',
        p.healing && 'plate--fixing',
        p.chaos && 'plate--chaos',
        p.recovered && 'plate--recovered',
        p.selected && 'plate--selected',
      )}
      onClick={() => p.onSelect(n.name)}
      aria-label={`${n.name}: ${s.title}, ${s.detail}. Open details.`}
    >
      {/* Remounted on every probe, so the flash replays. */}
      <i key={p.probeSeq} className={cx('led', p.probeSeq > 0 && 'led--probe')} aria-hidden />
      <span className="plate-name">
        <b>{n.name}</b>
        <span>{n.ip}:{n.port}</span>
      </span>
      <span className="meters">
        <Meter label="CPU" value={p.m?.cpu} />
        <Meter label="Mem" value={p.m?.mem} />
      </span>
      <span className="plate-status">
        <b>{s.title}</b>
        <span>{s.detail}</span>
      </span>
    </button>
  );
}

function RackImpl(p: Props) {
  const units = Math.max(MIN_UNITS, p.nodes.length + 1);
  const recovered: Record<string, Fx> = {};
  for (const f of p.fx) if (f.kind === 'healed') recovered[f.node] = f;

  return (
    <>
      <div className="rack" style={{ height: `calc(${units} * var(--u) + 20px)` }}>
        {Array.from({ length: units }, (_, i) => {
          const n = p.nodes[i];
          // Racks count units from the bottom up.
          return (
            <div className="slot" key={n ? n.name : `blank-${i}`}>
              <span className="unit-label" aria-hidden>{units - i}</span>
              {n ? (
                <Plate
                  node={n}
                  m={p.metrics[`${n.ip}:${n.port}`]}
                  healing={p.healing[n.name]}
                  chaos={p.chaos[n.name]}
                  recovered={recovered[n.name]}
                  probeSeq={p.probeSeq}
                  selected={p.selected === n.name}
                  now={p.now}
                  onSelect={p.onSelect}
                />
              ) : (
                <div className="blank">
                  {i === p.nodes.length && <button onClick={p.onRegister}>Add a node</button>}
                </div>
              )}
            </div>
          );
        })}
      </div>
      <div className="rack-foot" aria-hidden>
        <span><i style={{ background: 'var(--ok)' }} />Healthy</span>
        <span><i style={{ background: 'var(--down)' }} />Down</span>
        <span><i style={{ background: 'var(--fix)' }} />Being fixed</span>
        <span><i className="k-chaos" />Chaos experiment</span>
      </div>
    </>
  );
}

export const Rack = memo(RackImpl);
