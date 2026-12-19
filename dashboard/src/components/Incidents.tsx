import type { Remediation, RemediationSummary } from '../api/types';
import { clock, isoToMs, secs } from '../lib/format';

// Every remediation is an incident: something went wrong on a node, a
// runbook was matched, and (hopefully) the node came back. Newest first.

const ALERT_TEXT: Record<string, string> = {
  NodeDown: 'stopped answering health checks',
  DiskAlmostFull: 'is almost out of disk',
  HighCpuUsage: 'has been at high CPU for a while',
};

const STATE: Record<Remediation['state'], { label: string; tone: string }> = {
  pending_approval: { label: 'Needs approval', tone: 'warn' },
  queued: { label: 'Queued', tone: 'warn' },
  running: { label: 'Fixing', tone: 'warn' },
  succeeded: { label: 'Fixed', tone: 'ok' },
  failed: { label: 'Fix failed', tone: 'bad' },
  dry_run: { label: 'Dry run', tone: '' },
  skipped: { label: 'Not fixed', tone: '' },
  rejected: { label: 'Rejected', tone: '' },
};

// A node can come back without the fix working (a restart race, a fluke).
// That is a recovery, but not a self-heal, and it is not drawn as one.
const cameBack = (r: Remediation) =>
  r.recovery_seconds != null ? ` The node came back on its own after ${secs(r.recovery_seconds)}.` : '';

function sentence(r: Remediation): string {
  switch (r.state) {
    case 'pending_approval': return `${r.runbook} is ready to run once someone approves it.`;
    case 'queued': return `${r.runbook} is about to run.`;
    case 'running': return `Running ${r.runbook}.`;
    case 'succeeded':
      return r.recovery_seconds != null
        ? `${r.runbook} ran ${r.mode === 'auto' ? 'automatically' : 'after approval'} and the node is healthy again.`
        : `${r.runbook} finished. Waiting for the node to answer.`;
    case 'failed': return `${r.runbook} failed${r.reason ? `: ${r.reason}` : ''}.${cameBack(r)}`;
    case 'dry_run': return `Dry run: ${r.runbook} would have run ${r.action ? `“${r.action}”` : 'its action'}.`;
    case 'skipped': return `Not fixed${r.reason ? `: ${r.reason}` : ''}.${cameBack(r)}`;
    case 'rejected': return `Rejected${r.decided_by ? ` by ${r.decided_by}` : ''}. Nothing ran.`;
  }
}

// Where the recovery time went: waiting to start, running the fix, and the
// node coming back. The incident clock starts at the first signal, which can
// be before this remediation was created (an earlier fix attempt).
function Trace({ r }: { r: Remediation }) {
  if (r.state !== 'succeeded') return null;   // only a working fix gets a trace
  const total = r.recovery_seconds;
  const end = isoToMs(r.recovered_at);
  if (total == null || end == null || total <= 0) return null;
  const start = end - total * 1000;
  const started = isoToMs(r.started_at) ?? start;
  const finished = isoToMs(r.finished_at) ?? started;
  const part = (a: number, b: number) => Math.max(0, Math.min(b, end) - Math.max(a, start)) / (total * 1000);
  const wait = part(start, started);
  const run = part(started, finished);
  const back = Math.max(0, 1 - wait - run);
  const s = (f: number) => secs(f * total);
  return (
    <div className="trace" title={`Detected and queued ${s(wait)}, fix ran ${s(run)}, back to healthy ${s(back)}`}>
      <span className="trace-bar" aria-hidden>
        <i className="t-wait" style={{ width: `${wait * 100}%` }} />
        <i className="t-run" style={{ width: `${run * 100}%` }} />
        <i className="t-back" style={{ width: `${back * 100}%` }} />
      </span>
      <span className="trace-total ok">{secs(total)}</span>
    </div>
  );
}

interface Props {
  items: Remediation[];   // newest first
  summary: RemediationSummary | null;
  onApprove: (id: string) => void;
  onReject: (id: string) => void;
  onSelectNode: (name: string) => void;
}

export function Incidents({ items, summary, onApprove, onReject, onSelectNode }: Props) {
  const rows = items.slice(0, 40);
  return (
    <>
      <dl className="kpis">
        <div className="kpi"><dt>Fixed automatically</dt><dd>{summary?.succeeded ?? 0}</dd></div>
        <div className="kpi">
          <dt>Mean recovery</dt>
          <dd>{summary?.recoveries ? <>{summary.avg_recovery_seconds.toFixed(1)}<small>s</small></> : '–'}</dd>
        </div>
        <div className="kpi"><dt>Waiting for approval</dt><dd className={summary?.pending_approval ? 'warn' : ''}>{summary?.pending_approval ?? 0}</dd></div>
        <div className="kpi"><dt>Failed fixes</dt><dd className={summary?.failed ? 'bad' : ''}>{summary?.failed ?? 0}</dd></div>
      </dl>

      {rows.length === 0 ? (
        <p className="empty">
          <b>No incidents yet.</b> When a node fails, the runbook that fixes it shows up here with how long recovery took.
          To see one now, break a node from <b>Chaos experiments</b> below.
        </p>
      ) : (
        <ol className="incidents">
          {rows.map((r) => {
            const at = isoToMs(r.created_at);
            // "Fixed" only once the node is answering again; until then the
            // runbook has merely finished.
            const st = r.state === 'succeeded' && r.recovery_seconds == null
              ? { label: 'Fix ran', tone: 'warn' }
              : STATE[r.state];
            return (
              <li key={r.id} className="incident">
                <div className="incident-top">
                  <span className="incident-title">
                    <button className="link" onClick={() => onSelectNode(r.node)}>{r.node}</button>{' '}
                    {ALERT_TEXT[r.alert] ?? `raised ${r.alert}`}
                  </span>
                  <span className={`badge badge--${st.tone}`}>{st.label}</span>
                  <time className="incident-time">{at ? clock(at) : ''}</time>
                </div>
                <div className="incident-sub">{sentence(r)}</div>
                <Trace r={r} />
                {r.state === 'pending_approval' && (
                  <div className="incident-actions">
                    <button className="btn btn--sm btn--primary" onClick={() => onApprove(r.id)}>Run {r.runbook}</button>
                    <button className="btn btn--sm" onClick={() => onReject(r.id)}>Reject</button>
                  </div>
                )}
              </li>
            );
          })}
        </ol>
      )}
    </>
  );
}
