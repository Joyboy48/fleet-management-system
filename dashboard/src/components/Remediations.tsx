import type { Remediation, RemediationSummary } from '../api/types';
import { clock, cx, isoToMs, secs } from '../lib/format';

interface Props {
  items: Remediation[];   // newest first
  summary: RemediationSummary | null;
  onApprove: (id: string) => void;
  onReject: (id: string) => void;
  onSelectNode: (name: string) => void;
}

const STATE_LABEL: Record<Remediation['state'], string> = {
  pending_approval: 'needs approval',
  queued: 'queued',
  running: 'running',
  succeeded: 'succeeded',
  failed: 'failed',
  dry_run: 'dry run',
  skipped: 'skipped',
  rejected: 'rejected',
};

export function Remediations({ items, summary, onApprove, onReject, onSelectNode }: Props) {
  const rows = items.slice(0, 40);
  return (
    <section className="panel remediations">
      <header className="panel-head">
        <h2>Self-healing</h2>
        <span className="tag">{summary?.total ?? 0} remediations</span>
      </header>

      <div className="tiles">
        <div className="tile"><b className="ok">{summary?.succeeded ?? 0}</b><span>auto-fixed</span></div>
        <div className="tile"><b className={summary?.pending_approval ? 'warn' : ''}>{summary?.pending_approval ?? 0}</b><span>awaiting approval</span></div>
        <div className="tile"><b className={summary?.failed ? 'bad' : ''}>{summary?.failed ?? 0}</b><span>failed</span></div>
        <div className="tile"><b>{summary?.recoveries ? secs(summary.avg_recovery_seconds) : '—'}</b><span>mean time to recovery</span></div>
      </div>

      {rows.length === 0 ? (
        <p className="muted">No remediations yet. When a node fails, the matching runbook shows up here.</p>
      ) : (
        <div className="table-wrap">
          <table className="table">
            <thead>
              <tr><th>When</th><th>Node</th><th>Alert → runbook</th><th>State</th><th>Recovery</th><th /></tr>
            </thead>
            <tbody>
              {rows.map((r) => {
                const at = isoToMs(r.created_at);
                return (
                  <tr key={r.id} className={cx(r.state === 'pending_approval' && 'row--attention')}>
                    <td className="mono dim">{at ? clock(at) : ''}<div className="tiny">{r.id}</div></td>
                    <td><button className="link-btn" onClick={() => onSelectNode(r.node)}>{r.node}</button></td>
                    <td>
                      <span className="dim">{r.alert} →</span> {r.runbook}
                      <span className={cx('mode', `mode--${r.mode}`)}>{r.mode}</span>
                      {(r.reason || r.action) && <div className="tiny dim truncate" title={r.reason || r.action}>{r.reason || r.action}</div>}
                    </td>
                    <td><span className={cx('state', `state--${r.state}`)}>{STATE_LABEL[r.state]}</span></td>
                    <td className="mono">{r.recovery_seconds != null ? <span className="ok">{secs(r.recovery_seconds)}</span> : <span className="dim">—</span>}</td>
                    <td className="actions">
                      {r.state === 'pending_approval' && (
                        <>
                          <button className="btn btn--sm btn--ok" onClick={() => onApprove(r.id)}>Approve</button>
                          <button className="btn btn--sm btn--ghost" onClick={() => onReject(r.id)}>Reject</button>
                        </>
                      )}
                    </td>
                  </tr>
                );
              })}
            </tbody>
          </table>
        </div>
      )}
    </section>
  );
}
