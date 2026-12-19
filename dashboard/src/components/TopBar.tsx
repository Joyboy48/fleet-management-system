import type { RemediationSummary, GameDay } from '../api/types';
import { cx, secs, utcClock } from '../lib/format';
import type { Connection } from '../state/useFleet';

const CONNECTION: Record<Connection, { label: string; tone: string; title: string }> = {
  live:         { label: 'LIVE',         tone: 'ok',   title: 'Streaming events from the controller (GET /events)' },
  polling:      { label: 'POLLING',      tone: 'warn', title: 'Event stream down: refreshing every 3 s while it reconnects' },
  connecting:   { label: 'CONNECTING',   tone: 'warn', title: 'Opening the event stream' },
  reconnecting: { label: 'RECONNECTING', tone: 'warn', title: 'Lost the controller: retrying' },
  unauthorized: { label: 'LOCKED',       tone: 'bad',  title: 'The API key was rejected' },
  'no-key':     { label: 'NO KEY',       tone: 'bad',  title: 'Enter the API key to connect' },
};

interface Props {
  connection: Connection;
  up: number;
  total: number;
  summary: RemediationSummary | null;
  gameday: GameDay | null;
  now: number;
  grafanaUrl?: string;
  onPalette: () => void;
  onKey: () => void;
}

export function TopBar(p: Props) {
  const c = CONNECTION[p.connection];
  const allUp = p.total > 0 && p.up === p.total;
  return (
    <header className="topbar">
      <div className="brand">
        <svg viewBox="0 0 32 32" className="brand-mark" aria-hidden>
          <polygon points="16,2 28,9 28,23 16,30 4,23 4,9" />
          <circle cx="16" cy="16" r="4" />
        </svg>
        <div>
          <div className="brand-name">FLEET<span>//</span>CONTROL</div>
          <div className="brand-sub">self-healing linux fleet</div>
        </div>
      </div>

      <div className={cx('conn', `conn--${c.tone}`)} title={c.title}>
        <i className="conn-dot" />
        {c.label}
      </div>

      <div className="kpis">
        <div className="kpi">
          <div className="kpi-label">Fleet</div>
          <div className={cx('kpi-value', allUp ? 'ok' : p.total ? 'bad' : 'dim')}>
            {p.up}<span className="dim">/{p.total}</span> <small>UP</small>
          </div>
        </div>
        <div className="kpi">
          <div className="kpi-label">Auto-fixed</div>
          <div className="kpi-value">{p.summary?.succeeded ?? 0}</div>
        </div>
        <div className="kpi">
          <div className="kpi-label">MTTR last · avg</div>
          <div className="kpi-value">
            {p.summary?.recoveries ? secs(p.summary.last_recovery_seconds) : '—'}
            <span className="dim"> · {p.summary?.recoveries ? secs(p.summary.avg_recovery_seconds) : '—'}</span>
          </div>
        </div>
        <div className="kpi">
          <div className="kpi-label">Needs approval</div>
          <div className={cx('kpi-value', (p.summary?.pending_approval ?? 0) > 0 && 'warn')}>{p.summary?.pending_approval ?? 0}</div>
        </div>
        <div className="kpi">
          <div className="kpi-label">Last game day</div>
          <div className="kpi-value">
            {p.gameday && !p.gameday.finished ? (
              <span className="warn">running…</span>
            ) : p.gameday ? (
              <>
                <span className={p.gameday.failed + p.gameday.aborted ? 'bad' : 'ok'}>{p.gameday.passed}</span>
                <span className="dim">/{p.gameday.experiments.length} passed</span>
              </>
            ) : <span className="dim">—</span>}
          </div>
        </div>
      </div>

      <div className="topbar-actions">
        <div className="clock" title="UTC">{utcClock(p.now)} <span>UTC</span></div>
        {p.grafanaUrl && <a className="btn btn--ghost" href={p.grafanaUrl} target="_blank" rel="noreferrer noopener">Grafana ↗</a>}
        <button className="btn btn--ghost" onClick={p.onKey} title="API key">🔑</button>
        <button className="btn btn--palette" onClick={p.onPalette}>
          <span>Command</span> <kbd>Ctrl</kbd><kbd>K</kbd>
        </button>
      </div>
    </header>
  );
}
