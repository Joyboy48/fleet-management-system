import { describe, expect, it } from 'vitest';
import type { Experiment, FleetNode, Remediation, RemediationSummary } from '../api/types';
import { FX_TTL_MS, chaosByNode, healingByNode, initialState, nodeList, reducer, type FleetState } from './fleet';

const node = (name: string, status: FleetNode['status'] = 'UP'): FleetNode => ({ name, ip: name, port: 9100, status });

const summary: RemediationSummary = {
  total: 1, succeeded: 1, failed: 0, pending_approval: 0, skipped: 0, dry_run: 0,
  rejected: 0, recoveries: 1, avg_recovery_seconds: 2, last_recovery_seconds: 2,
};

const rem = (over: Partial<Remediation> = {}): Remediation => ({
  id: 'r-000001', runbook: 'restart-exporter', alert: 'NodeDown', node: 'node2', source: 'health-monitor',
  mode: 'auto', state: 'running', action: 'ssh fleet@node2', reason: '', decided_by: '',
  created_at: '', started_at: null, finished_at: null, recovered_at: null, recovery_seconds: null,
  exit_status: 0, output: '', ...over,
});

const exp = (over: Partial<Experiment> = {}): Experiment => ({
  id: 'x-000001', gameday_id: null, fault: 'kill-exporter', node: 'node1', hypothesis: 'heals',
  state: 'running', verdict: '', created_at: '', started_at: null, finished_at: null,
  detected_after: null, fixed_after: null, healthy_after: null, remediation_id: null,
  timeline: [{ at: 0, what: 'steady state OK: node1 UP' }], ...over,
});

function loaded(): FleetState {
  return reducer(initialState, { type: 'snapshot', now: 1000, nodes: [node('node1'), node('node2')] });
}
const ev = (s: FleetState, event: string, data: unknown, now = 2000) => reducer(s, { type: 'event', event, data, now });

describe('fleet reducer', () => {
  it('first snapshot fills state without flooding the feed', () => {
    const s = loaded();
    expect(s.ready).toBe(true);
    expect(nodeList(s).map((n) => n.name)).toEqual(['node1', 'node2']);
    expect(s.feed).toEqual([]);
  });

  it('a node going down and coming back shows up in the feed with an effect', () => {
    let s = ev(loaded(), 'node', { kind: 'status', from: 'UP', node: node('node2', 'DOWN') });
    expect(s.nodes.node2?.status).toBe('DOWN');
    expect(s.nodes.node2?.since).toBe(2000);
    expect(s.feed[0]).toMatchObject({ kind: 'down', node: 'node2' });
    expect(s.fx[0]).toMatchObject({ kind: 'down', node: 'node2' });

    s = ev(s, 'probe', { up: 2, total: 2, nodes: [{ name: 'node1', status: 'UP' }, { name: 'node2', status: 'UP' }] }, 3000);
    expect(s.feed[0]).toMatchObject({ kind: 'up', node: 'node2' });
    expect(s.probe.seq).toBe(1);
  });

  it('a probe never changes membership (it can race a registration)', () => {
    let s = ev(loaded(), 'node', { kind: 'registered', node: node('node3') });
    expect(s.feed[0]).toMatchObject({ kind: 'joined', node: 'node3' });
    s = ev(s, 'probe', { up: 2, total: 2, nodes: [{ name: 'node1', status: 'UP' }, { name: 'ghost', status: 'UP' }] });
    expect(Object.keys(s.nodes).sort()).toEqual(['node1', 'node2', 'node3']);
  });

  it('a remediation is reported once per state change, then the recovery', () => {
    let s = ev(loaded(), 'remediation', { change: 'state', remediation: rem(), summary });
    expect(healingByNode(s).node2?.id).toBe('r-000001');
    const feedLen = s.feed.length;
    s = ev(s, 'remediation', { change: 'state', remediation: rem(), summary });   // duplicate
    expect(s.feed.length).toBe(feedLen);

    s = ev(s, 'remediation', { change: 'state', remediation: rem({ state: 'succeeded' }), summary });
    s = ev(s, 'remediation', { change: 'recovered', remediation: rem({ state: 'succeeded', recovery_seconds: 2.04 }), summary });
    expect(s.feed[0]).toMatchObject({ kind: 'healed', text: 'node2 recovered in 2.0s' });
    expect(s.fx.at(-1)).toMatchObject({ kind: 'healed', node: 'node2' });
    expect(healingByNode(s).node2).toBeUndefined();
    expect(s.summary?.recoveries).toBe(1);
  });

  it('a recovery only credits the runbook when the runbook worked', () => {
    const recovered = (over: Partial<Remediation>) =>
      ev(loaded(), 'remediation', { change: 'recovered', remediation: rem({ recovery_seconds: 3, ...over }), summary }).feed[0];
    expect(recovered({ state: 'succeeded' })?.detail).toBe('Fixed by restart-exporter, with nobody involved');
    expect(recovered({ state: 'succeeded', mode: 'approve' })?.detail).toBe('Fixed by restart-exporter');
    expect(recovered({ state: 'failed' })?.detail).toBe('Came back on its own; restart-exporter did not fix it');
  });

  it('polling snapshots produce the same feed as events', () => {
    const s = reducer(loaded(), {
      type: 'snapshot', now: 5000,
      remediations: { summary, items: [rem({ state: 'succeeded', recovery_seconds: 3 })] },
    });
    expect(s.feed.map((f) => f.kind)).toEqual(['healed', 'heal']);
  });

  it('chaos: injection effect once, then the verdict and the game-day score', () => {
    let s = ev(loaded(), 'chaos', { experiment: exp(), busy: true, gameday: null });
    expect(s.feed).toEqual([]);
    const injectedExp = exp({ timeline: [...exp().timeline, { at: 0.1, what: 'injected kill-exporter' }] });
    s = ev(s, 'chaos', { experiment: injectedExp, busy: true, gameday: null });
    s = ev(s, 'chaos', { experiment: injectedExp, busy: true, gameday: null });
    expect(s.fx.filter((f) => f.kind === 'inject')).toHaveLength(1);
    expect(chaosByNode(s).node1?.id).toBe('x-000001');

    const g = { id: 'g-0001', experiments: ['x-000001'], finished: true, passed: 1, failed: 0, aborted: 0, avg_heal_seconds: 3.2 };
    s = ev(s, 'chaos', { experiment: { ...injectedExp, state: 'passed', verdict: 'self-healed in 3.2s' }, busy: false, gameday: g });
    expect(s.feed[0]).toMatchObject({ kind: 'chaos-pass', text: 'Game day finished: 1 of 1 experiments held' });
    expect(s.feed[1]).toMatchObject({ kind: 'chaos-pass', text: 'kill-exporter on node1: the fleet held up' });
    expect(s.chaos.busy).toBe(false);
    expect(chaosByNode(s).node1).toBeUndefined();
  });

  it('expires visual effects', () => {
    const s = ev(loaded(), 'command', { node: 'node1', user: 'fleet', command: 'uptime', ok: true, exit_status: 0 });
    expect(s.fx).toHaveLength(1);
    expect(reducer(s, { type: 'gc', now: 2000 + FX_TTL_MS - 1 }).fx).toHaveLength(1);
    expect(reducer(s, { type: 'gc', now: 2000 + FX_TTL_MS }).fx).toHaveLength(0);
  });

  it('a snapshot without a node removes it', () => {
    const s = reducer(loaded(), { type: 'snapshot', now: 9000, nodes: [node('node1')] });
    expect(Object.keys(s.nodes)).toEqual(['node1']);
    expect(s.feed[0]).toMatchObject({ kind: 'left', node: 'node2' });
  });
});
