interface Props {
  values: number[];
  max?: number;
  label: string;
  tone: 'cyan' | 'violet';
}

// A small area chart, 0..max. The latest value is the big number.
export function Sparkline({ values, max = 100, label, tone }: Props) {
  const w = 280;
  const h = 64;
  const last = values.at(-1);
  const pts = values.map((v, i) => {
    const x = values.length > 1 ? (i / (values.length - 1)) * w : w;
    const y = h - (Math.max(0, Math.min(max, v)) / max) * (h - 4) - 2;
    return [x, y] as const;
  });
  const line = pts.map(([x, y], i) => `${i ? 'L' : 'M'}${x.toFixed(1)},${y.toFixed(1)}`).join(' ');
  const area = pts.length ? `${line} L${w},${h} L0,${h} Z` : '';
  return (
    <figure className={`spark spark--${tone}`}>
      <figcaption>
        <span>{label}</span>
        <b>{last == null ? '—' : `${Math.round(last)}%`}</b>
      </figcaption>
      <svg viewBox={`0 0 ${w} ${h}`} preserveAspectRatio="none" aria-label={`${label} over the last 15 minutes`}>
        <line x1="0" x2={w} y1={h / 2} y2={h / 2} className="spark-mid" />
        {pts.length > 1 && <path d={area} className="spark-area" />}
        {pts.length > 1 && <path d={line} className="spark-line" />}
        {pts.length > 0 && <circle cx={pts.at(-1)![0]} cy={pts.at(-1)![1]} r="3" className="spark-dot" />}
      </svg>
    </figure>
  );
}
