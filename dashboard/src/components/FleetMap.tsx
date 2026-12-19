import { memo, useMemo, type CSSProperties } from 'react';
import type { Experiment, Remediation } from '../api/types';
import { ago, cx, pct } from '../lib/format';
import type { Fx, NodeView } from '../state/fleet';
import type { MetricsByEndpoint } from '../state/useMetrics';

// Live topology: the controller at the hub, nodes on an orbit around it.
// Every health cycle sends a probe pulse to each node and back (green or
// red); fixes, chaos and SSH commands animate along the links.

const W = 1000;
const H = 620;
const CX = W / 2;
const CY = H / 2 - 6;

interface Props {
  nodes: NodeView[];
  healing: Record<string, Remediation>;
  chaos: Record<string, Experiment>;
  fx: Fx[];
  probeSeq: number;
  probeInterval: number | undefined;
  metrics: MetricsByEndpoint;
  selected: string | null;
  now: number;
  onSelect: (name: string) => void;
}

interface Placed {
  node: NodeView;
  x: number;
  y: number;
}

function layout(nodes: NodeView[]): Placed[] {
  const n = nodes.length;
  // An ellipse uses the wide panel better than a circle.
  const rx = n <= 4 ? 280 : n <= 8 ? 340 : 380;
  const ry = n <= 4 ? 185 : n <= 8 ? 215 : 230;
  return nodes.map((node, i) => {
    const a = -Math.PI / 2 + (2 * Math.PI * i) / Math.max(n, 1);
    return { node, x: CX + rx * Math.cos(a), y: CY + ry * Math.sin(a) };
  });
}

const hexagon = (r: number) =>
  Array.from({ length: 6 }, (_, i) => {
    const a = Math.PI / 6 + (i * Math.PI) / 3;
    return `${(r * Math.cos(a)).toFixed(1)},${(r * Math.sin(a)).toFixed(1)}`;
  }).join(' ');

const vars = (o: Record<string, string | number>) => o as CSSProperties;

function FleetMapImpl(p: Props) {
  const placed = useMemo(() => layout(p.nodes), [p.nodes]);
  const byName = useMemo(() => Object.fromEntries(placed.map((pl) => [pl.node.name, pl])), [placed]);
  const up = p.nodes.filter((n) => n.status === 'UP').length;
  const down = p.nodes.filter((n) => n.status === 'DOWN').length;

  return (
    <div className="map">
      <svg className="map-svg" viewBox={`0 0 ${W} ${H}`} role="img" aria-label={`Fleet map: ${up} of ${p.nodes.length} nodes up`}>
        <defs>
          <pattern id="grid" width="40" height="40" patternUnits="userSpaceOnUse">
            <path d="M 40 0 L 0 0 0 40" fill="none" className="grid-line" />
          </pattern>
          <radialGradient id="hubGlow">
            <stop offset="0%" stopColor="var(--cyan)" stopOpacity="0.45" />
            <stop offset="100%" stopColor="var(--cyan)" stopOpacity="0" />
          </radialGradient>
          <radialGradient id="vignette" cx="50%" cy="50%" r="65%">
            <stop offset="60%" stopColor="#000" stopOpacity="0" />
            <stop offset="100%" stopColor="#000" stopOpacity="0.55" />
          </radialGradient>
          <linearGradient id="sweep" x1="0" y1="0" x2="1" y2="0">
            <stop offset="0%" stopColor="var(--cyan)" stopOpacity="0" />
            <stop offset="100%" stopColor="var(--cyan)" stopOpacity="0.22" />
          </linearGradient>
          <filter id="glow" x="-50%" y="-50%" width="200%" height="200%">
            <feGaussianBlur stdDeviation="6" result="b" />
            <feMerge>
              <feMergeNode in="b" />
              <feMergeNode in="SourceGraphic" />
            </feMerge>
          </filter>
        </defs>

        <rect width={W} height={H} fill="url(#grid)" />
        <ellipse cx={CX} cy={CY} rx={150} ry={100} className="orbit" />
        <ellipse cx={CX} cy={CY} rx={placed.length > 8 ? 380 : placed.length > 4 ? 340 : 280}
                 ry={placed.length > 8 ? 230 : placed.length > 4 ? 215 : 185} className="orbit orbit--main" />
        <ellipse cx={CX} cy={CY} rx={470} ry={290} className="orbit" />

        <g className="radar" style={vars({ transformOrigin: `${CX}px ${CY}px` })}>
          <path d={`M ${CX} ${CY} L ${CX + 470} ${CY} A 470 290 0 0 0 ${CX + 470 * Math.cos(-0.5)} ${CY + 290 * Math.sin(-0.5)} Z`} fill="url(#sweep)" />
        </g>

        {/* Links */}
        {placed.map(({ node, x, y }) => {
          const healing = p.healing[node.name];
          const chaos = p.chaos[node.name];
          return (
            <g key={`link-${node.name}`}>
              <line x1={CX} y1={CY} x2={x} y2={y}
                    className={cx('link', node.status === 'DOWN' && 'link--down', node.status === 'UNKNOWN' && 'link--unknown')} />
              {healing && <line x1={CX} y1={CY} x2={x} y2={y} className="link-beam link-beam--heal" />}
              {chaos && <line x1={CX} y1={CY} x2={x} y2={y} className="link-beam link-beam--chaos" />}
            </g>
          );
        })}

        {/* Probe pulses: out to every node, back green or red. Remounted per cycle. */}
        <g key={`probe-${p.probeSeq}`} className="probes">
          {p.probeSeq > 0 && placed.map(({ node, x, y }) => {
            const d = vars({ '--dx': `${x - CX}px`, '--dy': `${y - CY}px` });
            const back = vars({ '--dx': `${CX - x}px`, '--dy': `${CY - y}px` });
            return (
              <g key={node.name}>
                <circle cx={CX} cy={CY} r={3.5} className="probe-out" style={d} />
                <circle cx={x} cy={y} r={3.5} className={cx('probe-back', node.status === 'UP' ? 'probe-back--up' : 'probe-back--down')} style={back} />
              </g>
            );
          })}
          {p.probeSeq > 0 && <ellipse cx={CX} cy={CY} rx={70} ry={70} className="hub-ripple" />}
        </g>

        {/* Controller hub */}
        <g transform={`translate(${CX} ${CY})`} className="hub">
          <circle r={120} fill="url(#hubGlow)" />
          <circle r={78} className="hub-ring hub-ring--spin" />
          <circle r={66} className="hub-ring" />
          <polygon points={hexagon(54)} className="hub-core" filter="url(#glow)" />
          <polygon points={hexagon(54)} className="hub-core-line" />
          <text y={-6} className="hub-title">FLEET</text>
          <text y={12} className="hub-sub">CONTROLLER</text>
          <text y={30} className="hub-meta">
            {p.probeInterval ? `probe /${p.probeInterval}s` : 'probing'}
          </text>
        </g>

        {/* Nodes */}
        {placed.map(({ node, x, y }) => {
          const healing = p.healing[node.name];
          const chaos = p.chaos[node.name];
          const m = p.metrics[`${node.ip}:${node.port}`];
          const status = node.status.toLowerCase();
          return (
            <g key={node.name} transform={`translate(${x.toFixed(1)} ${y.toFixed(1)})`}
               className={cx('node', `node--${status}`, healing && 'node--healing', chaos && 'node--chaos', p.selected === node.name && 'node--selected')}
               onClick={() => p.onSelect(node.name)}
               onKeyDown={(e) => (e.key === 'Enter' || e.key === ' ') && p.onSelect(node.name)}
               role="button" tabIndex={0}
               aria-label={`${node.name}, ${node.status}${healing ? `, being fixed by ${healing.runbook}` : ''}${chaos ? `, chaos ${chaos.fault}` : ''}`}>
              <g className="node-body">
                <circle r={48} className="node-halo" />
                {chaos && <circle r={46} className="node-chaos-ring" />}
                {healing && <circle r={41} className="node-heal-ring" />}
                <circle r={34} className="node-ring" />
                <circle r={27} className="node-core" />
                <g className="node-icon" transform="translate(-10 -12)">
                  <rect width="20" height="6" rx="1.5" />
                  <rect y="9" width="20" height="6" rx="1.5" />
                  <rect y="18" width="20" height="6" rx="1.5" />
                  <circle cx="16" cy="3" r="1.2" className="node-led" />
                  <circle cx="16" cy="12" r="1.2" className="node-led" />
                  <circle cx="16" cy="21" r="1.2" className="node-led" />
                </g>
              </g>
              {(healing || chaos) && (
                <g transform="translate(0 -62)" className={cx('node-badge', chaos ? 'node-badge--chaos' : 'node-badge--heal')}>
                  <rect x={-74} y={-12} width={148} height={22} rx={11} />
                  <text y={4}>{chaos ? `⚡ ${chaos.fault}` : `⟳ ${healing!.runbook}`}</text>
                </g>
              )}
              <text y={56} className="node-name">{node.name}</text>
              <text y={72} className="node-meta">
                <tspan className={`node-status node-status--${status}`}>{node.status}</tspan>
                <tspan dx={6}>{ago(node.since, p.now)}</tspan>
              </text>
              {m && (
                <text y={88} className="node-metrics">
                  CPU {pct(m.cpu)} · MEM {pct(m.mem)}
                </text>
              )}
            </g>
          );
        })}

        {/* One-shot effects */}
        {p.fx.map((f) => {
          const at = byName[f.node];
          if (!at) return null;
          const { x, y } = at;
          switch (f.kind) {
            case 'down':
              return <circle key={f.id} cx={x} cy={y} r={36} className="fx-shock fx-shock--down" />;
            case 'joined':
              return <circle key={f.id} cx={x} cy={y} r={36} className="fx-shock fx-shock--joined" />;
            case 'healed':
              return (
                <g key={f.id}>
                  <circle cx={x} cy={y} r={36} className="fx-shock fx-shock--healed" />
                  <circle cx={x} cy={y} r={36} className="fx-shock fx-shock--healed fx-delay" />
                  <text x={x} y={y - 70} className="fx-float fx-float--healed">✓ {f.label}</text>
                </g>
              );
            case 'inject':
              return (
                <g key={f.id}>
                  <path d={`M ${x + 6} ${y - 150} L ${x - 10} ${y - 92} L ${x + 4} ${y - 88} L ${x - 8} ${y - 40}`} className="fx-bolt" />
                  <circle cx={x} cy={y} r={36} className="fx-shock fx-shock--chaos" />
                  <text x={x} y={y - 70} className="fx-float fx-float--chaos">⚡ {f.label}</text>
                </g>
              );
            case 'ssh':
              return (
                <g key={f.id}>
                  <line x1={CX} y1={CY} x2={x} y2={y} className="fx-ssh" />
                  <text x={x} y={y + 108} className="fx-float fx-float--ssh">$ {(f.label ?? '').slice(0, 28)}</text>
                </g>
              );
          }
          return null;
        })}

        <rect width={W} height={H} fill="url(#vignette)" pointerEvents="none" />
      </svg>

      <div className="map-hud map-hud--tl">
        <div className="hud-label">FLEET TOPOLOGY</div>
        <div className="hud-value">
          <span className="ok">{up}</span>
          <span className="dim"> / {p.nodes.length} UP</span>
          {down > 0 && <span className="bad"> · {down} DOWN</span>}
        </div>
      </div>
      <div className="map-hud map-hud--bl legend">
        <span><i className="dot dot--up" />up</span>
        <span><i className="dot dot--down" />down</span>
        <span><i className="dot dot--heal" />self-healing</span>
        <span><i className="dot dot--chaos" />chaos</span>
        <span><i className="dot dot--probe" />probe</span>
      </div>
      {p.nodes.length === 0 && (
        <div className="map-empty">
          <div className="map-empty-title">No nodes yet</div>
          <div>Register one from the command palette (<kbd>Ctrl</kbd> <kbd>K</kbd>).</div>
        </div>
      )}
    </div>
  );
}

export const FleetMap = memo(FleetMapImpl);
