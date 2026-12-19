import type { RemediationSummary } from '../api/types';
import { cx, secs } from '../lib/format';
import type { Connection } from '../state/useFleet';

const CONNECTION: Record<Connection, { label: string; tone: string; title: string }> = {
  live:         { label: 'Live',            tone: 'ok',   title: 'Changes arrive as they happen (GET /events)' },
  polling:      { label: 'Refreshing',      tone: 'warn', title: 'Live updates are down, so the page refreshes every 3 seconds while it reconnects' },
  connecting:   { label: 'Connecting',      tone: 'warn', title: 'Opening the live connection to the controller' },
  reconnecting: { label: 'Reconnecting',    tone: 'warn', title: 'Lost the controller, retrying' },
  unauthorized: { label: 'Key rejected',    tone: 'bad',  title: 'The controller rejected the API key' },
  'no-key':     { label: 'Not connected',   tone: 'bad',  title: 'Enter the API key to connect' },
};

interface Props {
  connection: Connection;
  up: number;
  down: number;
  total: number;
  fixing: number;
  summary: RemediationSummary | null;
  grafanaUrl?: string;
  onPalette: () => void;
  onKey: () => void;
}

// One sentence that answers "is everything OK?"
function Headline({ up, down, total, fixing, summary }: Pick<Props, 'up' | 'down' | 'total' | 'fixing' | 'summary'>) {
  if (total === 0) return <span>No nodes registered yet.</span>;
  const checking = total - up - down;   // not probed yet: neither up nor down
  return (
    <span>
      {down > 0
        ? <><span className="bad">{down} of {total} nodes down</span>.</>
        : checking > 0 ? <b>{up} of {total} nodes healthy.</b> : <b>All {total} nodes healthy.</b>}
      {checking > 0 && <> {checking} being checked.</>}
      {fixing > 0 && <> <span className="warn">{fixing} being fixed.</span></>}
      {summary && summary.recoveries > 0 && (
        <> {summary.succeeded} fixed automatically so far, last recovery took {secs(summary.last_recovery_seconds)}.</>
      )}
      {summary && summary.pending_approval > 0 && <> <span className="warn">{summary.pending_approval} waiting for approval.</span></>}
    </span>
  );
}

export function TopBar(p: Props) {
  const c = CONNECTION[p.connection];
  return (
    <header className="header">
      <div className="wordmark">
        <svg viewBox="0 0 22 22" aria-hidden>
          <rect x="1.5" y="3" width="19" height="5" rx="1" />
          <rect x="1.5" y="10" width="19" height="5" rx="1" />
          <circle cx="5" cy="5.5" r="1.3" />
          <circle cx="5" cy="12.5" r="1.3" />
          <rect x="1.5" y="17" width="19" height="2" rx="1" />
        </svg>
        Fleet
      </div>
      <span className={cx('conn', `conn--${c.tone}`)} title={c.title}><i />{c.label}</span>
      <div className="headline"><Headline up={p.up} down={p.down} total={p.total} fixing={p.fixing} summary={p.summary} /></div>
      <div className="header-actions">
        <button className="btn btn--quiet" onClick={p.onPalette}>Commands <kbd>Ctrl</kbd><kbd>K</kbd></button>
        {p.grafanaUrl && <a className="btn btn--quiet hide-sm" href={p.grafanaUrl} target="_blank" rel="noreferrer noopener">Grafana</a>}
        <button className="btn btn--quiet" onClick={p.onKey}>API key</button>
      </div>
    </header>
  );
}
