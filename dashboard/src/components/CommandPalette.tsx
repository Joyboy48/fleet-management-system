import { useEffect, useMemo, useRef, useState, type KeyboardEvent } from 'react';
import { cx } from '../lib/format';

export interface PaletteCommand {
  id: string;
  label: string;
  hint?: string;
  group: string;
  tone?: 'chaos' | 'bad';
  run: () => void;
}

interface Props {
  commands: PaletteCommand[];
  onClose: () => void;
}

// Every word of the query must appear, in any order.
function matches(c: PaletteCommand, q: string): boolean {
  const hay = `${c.group} ${c.label} ${c.hint ?? ''}`.toLowerCase();
  return q.toLowerCase().split(/\s+/).filter(Boolean).every((w) => hay.includes(w));
}

export function CommandPalette({ commands, onClose }: Props) {
  const [q, setQ] = useState('');
  const [active, setActive] = useState(0);
  const input = useRef<HTMLInputElement>(null);
  const shown = useMemo(() => commands.filter((c) => matches(c, q)).slice(0, 40), [commands, q]);

  useEffect(() => input.current?.focus(), []);
  useEffect(() => setActive(0), [q]);

  function choose(c: PaletteCommand | undefined) {
    if (!c) return;
    onClose();
    c.run();
  }

  function onKey(e: KeyboardEvent) {
    if (e.key === 'ArrowDown') { e.preventDefault(); setActive((a) => Math.min(a + 1, shown.length - 1)); }
    else if (e.key === 'ArrowUp') { e.preventDefault(); setActive((a) => Math.max(a - 1, 0)); }
    else if (e.key === 'Enter') { e.preventDefault(); choose(shown[active]); }
    else if (e.key === 'Escape') { e.preventDefault(); onClose(); }
  }

  let lastGroup = '';
  return (
    <div className="overlay" onMouseDown={onClose}>
      <div className="palette" onMouseDown={(e) => e.stopPropagation()} onKeyDown={onKey} role="dialog" aria-label="Command palette">
        <input ref={input} className="palette-input" value={q} onChange={(e) => setQ(e.target.value)}
               placeholder="Open a node, run an experiment, add a node" aria-label="Search commands" />
        <ul className="palette-list" role="listbox">
          {shown.length === 0 && <li className="palette-empty">No matching command</li>}
          {shown.map((c, i) => {
            const header = c.group !== lastGroup ? c.group : null;
            lastGroup = c.group;
            return (
              <li key={c.id} role="option" aria-selected={i === active}>
                {header && <div className="palette-group">{header}</div>}
                <button className={cx('palette-item', i === active && 'palette-item--active', c.tone && `palette-item--${c.tone}`)}
                        onMouseEnter={() => setActive(i)} onClick={() => choose(c)}>
                  <span>{c.label}</span>
                  {c.hint && <span className="palette-hint">{c.hint}</span>}
                </button>
              </li>
            );
          })}
        </ul>
        <div className="palette-foot"><span><kbd>↑</kbd> <kbd>↓</kbd> to move</span><span><kbd>Enter</kbd> to run</span><span><kbd>Esc</kbd> to close</span></div>
      </div>
    </div>
  );
}
