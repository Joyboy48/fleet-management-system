import { clock } from '../lib/format';
import type { FeedItem, FeedKind } from '../state/fleet';

// Everything the controller did or saw, newest first, as a plain log.

const TONE: Record<FeedKind, string> = {
  down: 'down', up: 'ok', joined: 'ok', left: '',
  heal: 'fix', healed: 'ok', 'heal-failed': 'bad', approval: 'fix', info: '',
  chaos: 'chaos', 'chaos-pass': 'ok', 'chaos-fail': 'bad',
  ssh: 'ssh',
};

export type Filter = 'all' | 'incidents' | 'chaos' | 'commands';
const FILTERS: { key: Filter; label: string; match: (k: FeedKind) => boolean }[] = [
  { key: 'all', label: 'All', match: () => true },
  { key: 'incidents', label: 'Incidents', match: (k) => ['down', 'up', 'heal', 'healed', 'heal-failed', 'approval'].includes(k) },
  { key: 'chaos', label: 'Chaos', match: (k) => k.startsWith('chaos') },
  { key: 'commands', label: 'Commands', match: (k) => k === 'ssh' },
];

export function ActivityFilter({ value, onChange }: { value: Filter; onChange: (f: Filter) => void }) {
  return (
    <div className="segmented" role="tablist" aria-label="Show">
      {FILTERS.map((f) => (
        <button key={f.key} role="tab" aria-selected={value === f.key} onClick={() => onChange(f.key)}>{f.label}</button>
      ))}
    </div>
  );
}

interface Props {
  items: FeedItem[];
  filter: Filter;
  onSelectNode: (name: string) => void;
}

export function ActivityFeed({ items, filter, onSelectNode }: Props) {
  const match = FILTERS.find((f) => f.key === filter)!.match;
  const shown = items.filter((i) => match(i.kind));
  if (shown.length === 0) {
    return (
      <p className="empty">
        {filter === 'commands'
          ? 'No commands yet. Open a node and run one from its terminal.'
          : 'Nothing has happened since this page opened. Node failures, fixes, experiments and commands appear here as they happen.'}
      </p>
    );
  }
  return (
    <ol className="log" aria-live="polite">
      {shown.map((i) => (
        <li key={i.id}>
          <time>{clock(i.at)}</time>
          <i className={`tone tone--${TONE[i.kind]}`} aria-hidden />
          <span>
            {i.kind === 'ssh' ? <span className="cmd">{i.text}</span> : i.node ? (
              <button className="link" onClick={() => onSelectNode(i.node!)}>{i.text}</button>
            ) : i.text}
            {i.detail && <span className="detail">{i.detail}</span>}
          </span>
        </li>
      ))}
    </ol>
  );
}
