// Fleet state for the UI, as a pure reducer.
//
// Snapshots (REST) and live events (SSE) carry the same objects, and both go
// through the same upsert functions. Each upsert compares with what we had
// and emits feed items and visual effects for real changes, so the feed
// looks the same whether we're streaming or falling back to polling.

import type {
  ChaosEvent, ChaosStatus, CommandEvent, Experiment, Fault, FleetNode, GameDay,
  NodeEvent, NodeStatus, ProbeEvent, Remediation, RemediationEvent, RemediationList,
  RemediationSummary,
} from '../api/types';

export type FeedKind =
  | 'down' | 'up' | 'joined' | 'left'
  | 'heal' | 'healed' | 'heal-failed' | 'approval' | 'info'
  | 'chaos' | 'chaos-pass' | 'chaos-fail'
  | 'ssh';

export interface FeedItem {
  id: number;
  at: number;          // ms since epoch, when we learned about it
  kind: FeedKind;
  node?: string;
  text: string;
  detail?: string;
}

export type FxKind = 'down' | 'healed' | 'inject' | 'ssh' | 'joined';

export interface Fx {
  id: number;
  kind: FxKind;
  node: string;
  at: number;
  label?: string;
}

export interface NodeView extends FleetNode {
  since: number;       // when the status last changed (ms), as far as we know
}

export interface ChaosView {
  enabled: boolean;
  targets: '*' | string[];
  faults: Fault[];
  busy: boolean;
  experiments: Record<string, Experiment>;
  gameday: GameDay | null;
}

export interface FleetState {
  ready: boolean;                 // first snapshot applied
  nodes: Record<string, NodeView>;
  remediations: Record<string, Remediation>;
  summary: RemediationSummary | null;
  chaos: ChaosView;
  feed: FeedItem[];               // newest first
  fx: Fx[];
  probe: { seq: number; at: number };
  seq: number;                    // id source for feed items and fx
}

export type Action =
  | {
      type: 'snapshot';
      now: number;
      nodes?: FleetNode[];
      remediations?: RemediationList;
      chaos?: ChaosStatus;
    }
  | { type: 'event'; now: number; event: string; data: unknown }
  | { type: 'gc'; now: number };

export const FEED_LIMIT = 150;
export const FX_TTL_MS = 3500;
const KEEP_REMEDIATIONS = 200;
const KEEP_EXPERIMENTS = 60;

export const initialState: FleetState = {
  ready: false,
  nodes: {},
  remediations: {},
  summary: null,
  chaos: { enabled: false, targets: [], faults: [], busy: false, experiments: {}, gameday: null },
  feed: [],
  fx: [],
  probe: { seq: 0, at: 0 },
  seq: 0,
};

// A mutable working copy: reducer steps edit it, then it's returned as the
// new (immutable from the outside) state.
type Draft = FleetState;

function draft(s: FleetState): Draft {
  return {
    ...s,
    nodes: { ...s.nodes },
    remediations: { ...s.remediations },
    chaos: { ...s.chaos, experiments: { ...s.chaos.experiments } },
    feed: s.feed,
    fx: s.fx,
  };
}

function feed(d: Draft, now: number, item: Omit<FeedItem, 'id' | 'at'>): void {
  d.seq += 1;
  d.feed = [{ id: d.seq, at: now, ...item }, ...d.feed].slice(0, FEED_LIMIT);
}

function fx(d: Draft, now: number, kind: FxKind, node: string, label?: string): void {
  d.seq += 1;
  d.fx = [...d.fx, { id: d.seq, kind, node, at: now, label }];
}

const secs = (n: number) => `${n.toFixed(1)}s`;

// ── Nodes ────────────────────────────────────────────────────────────────────

function upsertNode(d: Draft, n: Partial<FleetNode> & { name: string; status: NodeStatus }, now: number): void {
  const prev = d.nodes[n.name];
  if (!prev) {
    d.nodes[n.name] = { ip: '', port: 0, ...n, since: now };
    if (d.ready) {
      feed(d, now, { kind: 'joined', node: n.name, text: `${n.name} joined the fleet`, detail: n.ip ? `${n.ip}:${n.port}` : undefined });
      fx(d, now, 'joined', n.name);
    }
    return;
  }
  const changed = prev.status !== n.status;
  d.nodes[n.name] = { ...prev, ...n, since: changed ? now : prev.since };
  if (!changed || !d.ready) return;
  if (n.status === 'DOWN') {
    feed(d, now, { kind: 'down', node: n.name, text: `${n.name} stopped answering health checks` });
    fx(d, now, 'down', n.name);
  } else if (n.status === 'UP' && prev.status === 'DOWN') {
    feed(d, now, { kind: 'up', node: n.name, text: `${n.name} is answering again` });
  }
}

function removeNode(d: Draft, name: string, now: number): void {
  if (!d.nodes[name]) return;
  delete d.nodes[name];
  if (d.ready) feed(d, now, { kind: 'left', node: name, text: `${name} left the fleet` });
}

// ── Remediations ─────────────────────────────────────────────────────────────

function upsertRemediation(d: Draft, r: Remediation, now: number): void {
  const prev = d.remediations[r.id];
  d.remediations[r.id] = r;
  if (!d.ready) return;

  if (!prev || prev.state !== r.state) {
    const where = `${r.runbook} on ${r.node}`;
    switch (r.state) {
      case 'pending_approval':
        feed(d, now, { kind: 'approval', node: r.node, text: `${where} is waiting for approval`, detail: `Raised by ${r.alert}` });
        break;
      case 'running':
        feed(d, now, { kind: 'heal', node: r.node, text: `Running ${where}`, detail: `Raised by ${r.alert}, ${r.mode === 'auto' ? 'runs automatically' : r.mode === 'approve' ? 'approved' : r.mode}` });
        break;
      case 'succeeded':
        feed(d, now, { kind: 'heal', node: r.node, text: `${where} finished`, detail: 'Waiting for the node to answer again' });
        break;
      case 'failed':
        feed(d, now, { kind: 'heal-failed', node: r.node, text: `${where} failed`, detail: r.reason || undefined });
        break;
      case 'dry_run':
        feed(d, now, { kind: 'info', node: r.node, text: `Dry run: ${where}`, detail: r.action || undefined });
        break;
      case 'skipped':
        feed(d, now, { kind: 'info', node: r.node, text: `Skipped ${where}`, detail: r.reason || undefined });
        break;
      case 'rejected':
        feed(d, now, { kind: 'info', node: r.node, text: `Rejected ${where}`, detail: r.reason || undefined });
        break;
      case 'queued':
        break;   // running follows within moments
    }
  }
  if (r.recovery_seconds != null && prev?.recovery_seconds == null) {
    feed(d, now, {
      kind: 'healed', node: r.node,
      text: `${r.node} recovered in ${secs(r.recovery_seconds)}`,
      // Only claim the fix when it worked, and "nobody involved" only when
      // nobody had to approve it.
      detail: r.state !== 'succeeded' ? `Came back on its own; ${r.runbook} did not fix it`
        : r.mode === 'auto' ? `Fixed by ${r.runbook}, with nobody involved`
        : `Fixed by ${r.runbook}`,
    });
    fx(d, now, 'healed', r.node, secs(r.recovery_seconds));
  }
}

function trimRemediations(d: Draft): void {
  const ids = Object.keys(d.remediations);
  if (ids.length <= KEEP_REMEDIATIONS) return;
  ids.sort();   // r-000001 ... sort by age
  for (const id of ids.slice(0, ids.length - KEEP_REMEDIATIONS)) delete d.remediations[id];
}

// ── Chaos ────────────────────────────────────────────────────────────────────

const injected = (e: Experiment | undefined) => !!e?.timeline.some((t) => t.what.startsWith('injected'));

function upsertExperiment(d: Draft, e: Experiment, now: number): void {
  const prev = d.chaos.experiments[e.id];
  d.chaos.experiments[e.id] = e;
  if (!d.ready) return;

  if (e.node && injected(e) && !injected(prev)) {
    feed(d, now, { kind: 'chaos', node: e.node, text: `Injected ${e.fault} into ${e.node}`, detail: e.hypothesis === 'heals' ? 'Expecting the fleet to fix it' : 'Expecting the node to stay healthy' });
    fx(d, now, 'inject', e.node, e.fault);
  }
  if (prev?.state === e.state) return;
  if (e.state === 'passed') {
    feed(d, now, { kind: 'chaos-pass', node: e.node ?? undefined, text: `${e.fault} on ${e.node ?? 'a node'}: the fleet held up`, detail: e.verdict });
  } else if (e.state === 'failed') {
    feed(d, now, { kind: 'chaos-fail', node: e.node ?? undefined, text: `${e.fault} on ${e.node ?? 'a node'}: the fleet did not recover`, detail: e.verdict });
  } else if (e.state === 'aborted') {
    feed(d, now, { kind: 'info', node: e.node ?? undefined, text: `${e.fault} on ${e.node ?? 'a node'} was stopped`, detail: e.verdict });
  }
}

function setGameday(d: Draft, g: GameDay | null, now: number): void {
  const prev = d.chaos.gameday;
  d.chaos.gameday = g;
  if (!d.ready || !g || !g.finished) return;
  if (prev?.id === g.id && prev.finished) return;
  const total = g.passed + g.failed + g.aborted;
  feed(d, now, {
    kind: g.failed + g.aborted === 0 ? 'chaos-pass' : 'chaos-fail',
    text: `Game day finished: ${g.passed} of ${total} experiments held`,
    detail: g.avg_heal_seconds > 0 ? `Average recovery ${secs(g.avg_heal_seconds)}` : undefined,
  });
}

function trimExperiments(d: Draft): void {
  const ids = Object.keys(d.chaos.experiments);
  if (ids.length <= KEEP_EXPERIMENTS) return;
  ids.sort();
  for (const id of ids.slice(0, ids.length - KEEP_EXPERIMENTS)) delete d.chaos.experiments[id];
}

// ── Reducer ──────────────────────────────────────────────────────────────────

function applySnapshot(d: Draft, a: Extract<Action, { type: 'snapshot' }>): void {
  if (a.nodes) {
    const seen = new Set<string>();
    for (const n of a.nodes) {
      seen.add(n.name);
      upsertNode(d, n, a.now);
    }
    for (const name of Object.keys(d.nodes)) if (!seen.has(name)) removeNode(d, name, a.now);
  }
  if (a.remediations) {
    // Oldest first, so the feed reads in order when polling catches up.
    for (const r of [...a.remediations.items].reverse()) upsertRemediation(d, r, a.now);
    d.summary = a.remediations.summary;
    trimRemediations(d);
  }
  if (a.chaos) {
    if (a.chaos.enabled) {
      d.chaos.enabled = true;
      d.chaos.targets = a.chaos.targets;
      d.chaos.faults = a.chaos.faults;
      d.chaos.busy = a.chaos.busy;
      for (const e of [...a.chaos.experiments].reverse()) upsertExperiment(d, e, a.now);
      setGameday(d, a.chaos.gameday, a.now);
      trimExperiments(d);
    } else {
      d.chaos = { ...initialState.chaos, experiments: {} };
    }
  }
}

function applyEvent(d: Draft, event: string, data: unknown, now: number): void {
  switch (event) {
    case 'probe': {
      const p = data as ProbeEvent;
      d.probe = { seq: d.probe.seq + 1, at: now };
      // Statuses only. Membership comes from node events and snapshots: a
      // probe's registry snapshot can predate a registration it races with.
      for (const n of p.nodes) {
        if (d.nodes[n.name]) upsertNode(d, { name: n.name, status: n.status }, now);
      }
      break;
    }
    case 'node': {
      const e = data as NodeEvent;
      if (e.kind === 'removed') removeNode(d, e.node.name, now);
      else upsertNode(d, e.node, now);
      break;
    }
    case 'remediation': {
      const e = data as RemediationEvent;
      upsertRemediation(d, e.remediation, now);
      d.summary = e.summary;
      trimRemediations(d);
      break;
    }
    case 'chaos': {
      const e = data as ChaosEvent;
      d.chaos.enabled = true;
      upsertExperiment(d, e.experiment, now);
      d.chaos.busy = e.busy;
      setGameday(d, e.gameday, now);
      trimExperiments(d);
      break;
    }
    case 'command': {
      const e = data as CommandEvent;
      feed(d, now, {
        kind: 'ssh', node: e.node,
        text: `${e.user}@${e.node}: ${e.command}`,
        detail: e.ok ? `Exited with ${e.exit_status}` : 'The SSH connection failed',
      });
      fx(d, now, 'ssh', e.node, e.command);
      break;
    }
    default:
      break;
  }
}

export function reducer(state: FleetState, action: Action): FleetState {
  switch (action.type) {
    case 'snapshot': {
      const d = draft(state);
      applySnapshot(d, action);
      d.ready = true;
      return d;
    }
    case 'event': {
      const d = draft(state);
      applyEvent(d, action.event, action.data, action.now);
      return d;
    }
    case 'gc': {
      const fresh = state.fx.filter((f) => action.now - f.at < FX_TTL_MS);
      return fresh.length === state.fx.length ? state : { ...state, fx: fresh };
    }
  }
}

// ── Selectors ────────────────────────────────────────────────────────────────

export const nodeList = (s: FleetState): NodeView[] =>
  Object.values(s.nodes).sort((a, b) => a.name.localeCompare(b.name, undefined, { numeric: true }));

export const remediationList = (s: FleetState): Remediation[] =>
  Object.values(s.remediations).sort((a, b) => b.id.localeCompare(a.id));

export const experimentList = (s: FleetState): Experiment[] =>
  Object.values(s.chaos.experiments).sort((a, b) => b.id.localeCompare(a.id));

// The fix in progress on each node, if any.
export function healingByNode(s: FleetState): Record<string, Remediation> {
  const out: Record<string, Remediation> = {};
  for (const r of Object.values(s.remediations)) {
    if (r.state === 'running' || r.state === 'queued') out[r.node] = r;
  }
  return out;
}

// The chaos experiment running on each node, if any.
export function chaosByNode(s: FleetState): Record<string, Experiment> {
  const out: Record<string, Experiment> = {};
  for (const e of Object.values(s.chaos.experiments)) {
    if (e.state === 'running' && e.node) out[e.node] = e;
  }
  return out;
}

export const runningExperiment = (s: FleetState): Experiment | undefined =>
  experimentList(s).find((e) => e.state === 'running') ??
  experimentList(s).find((e) => e.state === 'pending');

export function isChaosTarget(s: FleetState, node: string): boolean {
  return s.chaos.enabled && (s.chaos.targets === '*' || s.chaos.targets.includes(node));
}
