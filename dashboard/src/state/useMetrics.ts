import { useEffect, useState } from 'react';

// Live CPU and memory per node, straight from Prometheus (which allows
// cross-origin reads by default). Optional: without Prometheus the UI just
// shows no metrics.

export interface NodeMetrics {
  cpu?: number;   // percent
  mem?: number;   // percent
}

export type MetricsByEndpoint = Record<string, NodeMetrics>;   // "ip:port"

const CPU = '100 - avg by (instance) (rate(node_cpu_seconds_total{mode="idle"}[1m])) * 100';
const MEM = '(1 - node_memory_MemAvailable_bytes / node_memory_MemTotal_bytes) * 100';

interface PromVector {
  status: string;
  data: { result: { metric: { instance?: string }; value: [number, string] }[] };
}
interface PromMatrix {
  status: string;
  data: { result: { metric: { instance?: string }; values: [number, string][] }[] };
}

async function query<T>(base: string, path: string, params: Record<string, string>, signal: AbortSignal): Promise<T> {
  const url = `${base.replace(/\/$/, '')}${path}?${new URLSearchParams(params)}`;
  const res = await fetch(url, { signal, credentials: 'omit', referrerPolicy: 'no-referrer' });
  if (!res.ok) throw new Error(`Prometheus HTTP ${res.status}`);
  return (await res.json()) as T;
}

export function useFleetMetrics(promUrl: string | undefined, everyMs = 5000): { metrics: MetricsByEndpoint; ok: boolean } {
  const [metrics, setMetrics] = useState<MetricsByEndpoint>({});
  const [ok, setOk] = useState(false);

  useEffect(() => {
    if (!promUrl) return;
    let ctrl = new AbortController();
    const load = async () => {
      ctrl.abort();
      ctrl = new AbortController();
      try {
        const [cpu, mem] = await Promise.all([
          query<PromVector>(promUrl, '/api/v1/query', { query: CPU }, ctrl.signal),
          query<PromVector>(promUrl, '/api/v1/query', { query: MEM }, ctrl.signal),
        ]);
        const out: MetricsByEndpoint = {};
        for (const r of cpu.data.result) if (r.metric.instance) (out[r.metric.instance] ??= {}).cpu = Number(r.value[1]);
        for (const r of mem.data.result) if (r.metric.instance) (out[r.metric.instance] ??= {}).mem = Number(r.value[1]);
        setMetrics(out);
        setOk(true);
      } catch (e) {
        if ((e as Error).name !== 'AbortError') setOk(false);
      }
    };
    void load();
    const t = setInterval(load, everyMs);
    return () => {
      clearInterval(t);
      ctrl.abort();
    };
  }, [promUrl, everyMs]);

  return { metrics, ok };
}

export interface Series {
  cpu: number[];
  mem: number[];
}

// The last `minutes` of CPU and memory for one node, for the sparklines.
export function useNodeSeries(promUrl: string | undefined, endpoint: string | undefined, minutes = 15): Series | null | 'error' {
  const [series, setSeries] = useState<Series | null | 'error'>(null);

  useEffect(() => {
    if (!promUrl || !endpoint) return;
    const ctrl = new AbortController();
    const load = async () => {
      const end = Math.floor(Date.now() / 1000);
      const range = { start: String(end - minutes * 60), end: String(end), step: '15' };
      const sel = `instance="${endpoint.replace(/["\\]/g, '')}"`;
      try {
        const [cpu, mem] = await Promise.all([
          query<PromMatrix>(promUrl, '/api/v1/query_range',
            { query: `100 - avg(rate(node_cpu_seconds_total{mode="idle",${sel}}[1m])) * 100`, ...range }, ctrl.signal),
          query<PromMatrix>(promUrl, '/api/v1/query_range',
            { query: `(1 - node_memory_MemAvailable_bytes{${sel}} / node_memory_MemTotal_bytes{${sel}}) * 100`, ...range }, ctrl.signal),
        ]);
        const values = (m: PromMatrix) => (m.data.result[0]?.values ?? []).map((v) => Number(v[1]));
        setSeries({ cpu: values(cpu), mem: values(mem) });
      } catch (e) {
        if ((e as Error).name !== 'AbortError') setSeries('error');
      }
    };
    setSeries(null);
    void load();
    const t = setInterval(load, 15_000);
    return () => {
      clearInterval(t);
      ctrl.abort();
    };
  }, [promUrl, endpoint, minutes]);

  return series;
}
