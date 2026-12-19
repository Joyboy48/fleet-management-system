import { useState } from 'react';
import { clock, cx } from '../lib/format';
import type { FeedItem, FeedKind } from '../state/fleet';

const ICON: Record<FeedKind, string> = {
  down: '▼', up: '▲', joined: '＋', left: '－',
  heal: '⟳', healed: '✓', 'heal-failed': '✕', approval: '?', info: '·',
  chaos: '⚡', 'chaos-pass': '✓', 'chaos-fail': '✕',
  ssh: '$',
};

type Filter = 'all' | 'incidents' | 'chaos' | 'ssh';
const MATCH: Record<Filter, (k: FeedKind) => boolean> = {
  all: () => true,
  incidents: (k) => ['down', 'up', 'heal', 'healed', 'heal-failed', 'approval'].includes(k),
  chaos: (k) => k.startsWith('chaos'),
  ssh: (k) => k === 'ssh',
};

interface Props {
  items: FeedItem[];
  onSelectNode: (name: string) => void;
}

export function ActivityFeed({ items, onSelectNode }: Props) {
  const [filter, setFilter] = useState<Filter>('all');
  const shown = items.filter((i) => MATCH[filter](i.kind));
  return (
    <section className="panel feed">
      <header className="panel-head">
        <h2>Live feed</h2>
        <div className="chips" role="tablist">
          {(Object.keys(MATCH) as Filter[]).map((f) => (
            <button key={f} role="tab" aria-selected={filter === f} className={cx('chip', filter === f && 'chip--on')} onClick={() => setFilter(f)}>
              {f}
            </button>
          ))}
        </div>
      </header>
      <ol className="feed-list" aria-live="polite">
        {shown.length === 0 && (
          <li className="feed-empty">
            Quiet. Break something from the <b>Chaos Lab</b> and watch the fleet fix it.
          </li>
        )}
        {shown.map((i) => (
          <li key={i.id} className={cx('feed-item', `feed-item--${i.kind}`)}>
            <span className="feed-icon" aria-hidden>{ICON[i.kind]}</span>
            <div className="feed-body">
              <div className="feed-text">
                {i.node ? (
                  <button className="link-btn" onClick={() => onSelectNode(i.node!)}>{i.text}</button>
                ) : i.text}
              </div>
              {i.detail && <div className="feed-detail">{i.detail}</div>}
            </div>
            <time className="feed-time">{clock(i.at)}</time>
          </li>
        ))}
      </ol>
    </section>
  );
}
