// Shapes of the controller's REST API and /events stream (see
// controller/src/api/json_views.cpp). Events carry the same objects as the
// REST responses, so both are applied the same way.

export type NodeStatus = 'UP' | 'DOWN' | 'UNKNOWN';

export interface FleetNode {
  name: string;
  ip: string;
  port: number;
  status: NodeStatus;
}

export type RemediationState =
  | 'pending_approval' | 'queued' | 'running' | 'succeeded'
  | 'failed' | 'dry_run' | 'skipped' | 'rejected';

export type RemediationMode = 'auto' | 'approve' | 'dry-run';

export interface Remediation {
  id: string;
  runbook: string;
  alert: string;
  node: string;
  source: string;
  mode: RemediationMode;
  state: RemediationState;
  action: string;
  reason: string;
  decided_by: string;
  created_at: string;
  started_at: string | null;
  finished_at: string | null;
  recovered_at: string | null;
  recovery_seconds: number | null;
  exit_status: number;
  output: string;
}

export interface RemediationSummary {
  total: number;
  succeeded: number;
  failed: number;
  pending_approval: number;
  skipped: number;
  dry_run: number;
  rejected: number;
  recoveries: number;
  avg_recovery_seconds: number;
  last_recovery_seconds: number;
}

export interface RemediationList {
  summary: RemediationSummary;
  items: Remediation[];
}

export type ExperimentState = 'pending' | 'running' | 'passed' | 'failed' | 'aborted';
export type Hypothesis = 'heals' | 'stays-healthy';

export interface Experiment {
  id: string;
  gameday_id: string | null;
  fault: string;
  node: string | null;
  hypothesis: Hypothesis;
  state: ExperimentState;
  verdict: string;
  created_at: string;
  started_at: string | null;
  finished_at: string | null;
  detected_after: number | null;
  fixed_after: number | null;
  healthy_after: number | null;
  remediation_id: string | null;
  timeline: { at: number; what: string }[];
}

export interface Fault {
  name: string;
  description: string;
  hypothesis: Hypothesis;
  duration_seconds: number;
  within_seconds: number;
}

export interface GameDay {
  id: string;
  experiments: string[];
  finished: boolean;
  passed: number;
  failed: number;
  aborted: number;
  avg_heal_seconds: number;
}

export type ChaosStatus =
  | { enabled: false }
  | {
      enabled: true;
      targets: '*' | string[];
      faults: Fault[];
      busy: boolean;
      experiments: Experiment[];
      gameday: GameDay | null;
    };

export interface UiConfig {
  prometheus_url: string;
  grafana_url: string;
  health_interval_seconds: number;
  chaos_enabled: boolean;
  events: boolean;
}

export interface CommandResult {
  node: string;
  host: string;
  command: string;
  ok: boolean;
  exit_status: number;
  stdout: string;
  stderr: string;
  truncated: boolean;
  error?: string;
}

// ── /events payloads ─────────────────────────────────────────────────────────

export interface ProbeEvent {
  up: number;
  total: number;
  nodes: { name: string; status: NodeStatus }[];
}

export interface NodeEvent {
  kind: 'registered' | 'removed' | 'status';
  from?: NodeStatus;
  node: Partial<FleetNode> & { name: string; status: NodeStatus };
}

export interface RemediationEvent {
  change: 'state' | 'recovered';
  remediation: Remediation;
  summary: RemediationSummary;
}

export interface ChaosEvent {
  experiment: Experiment;
  busy: boolean;
  gameday: GameDay | null;
}

export interface CommandEvent {
  node: string;
  user: string;
  command: string;
  ok: boolean;
  exit_status: number;
}

export type FleetEvent =
  | { type: 'probe'; data: ProbeEvent }
  | { type: 'node'; data: NodeEvent }
  | { type: 'remediation'; data: RemediationEvent }
  | { type: 'chaos'; data: ChaosEvent }
  | { type: 'command'; data: CommandEvent };
