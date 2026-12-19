import { useCallback, useMemo, useRef, useState } from 'react';
import { ActivityFeed } from './components/ActivityFeed';
import { ChaosLab } from './components/ChaosLab';
import { CommandPalette, type PaletteCommand } from './components/CommandPalette';
import { KeyDialog, RegisterDialog, Toasts, type Toast } from './components/Dialogs';
import { FleetMap } from './components/FleetMap';
import { NodeDrawer } from './components/NodeDrawer';
import { Remediations } from './components/Remediations';
import { TopBar } from './components/TopBar';
import { useHotkey, useNow } from './lib/hooks';
import {
  chaosByNode, experimentList, healingByNode, isChaosTarget, nodeList, remediationList, runningExperiment,
} from './state/fleet';
import { useFleet } from './state/useFleet';
import { useFleetMetrics } from './state/useMetrics';

export default function App() {
  const fleet = useFleet();
  const { state, api, config } = fleet;
  const now = useNow(1000);
  const { metrics } = useFleetMetrics(config?.prometheus_url);

  const [selected, setSelected] = useState<string | null>(null);
  const [palette, setPalette] = useState(false);
  const [register, setRegister] = useState(false);
  const [keyDialog, setKeyDialog] = useState(false);
  const [toasts, setToasts] = useState<Toast[]>([]);
  const toastSeq = useRef(0);

  const nodes = useMemo(() => nodeList(state), [state.nodes]); // eslint-disable-line react-hooks/exhaustive-deps
  const remediations = useMemo(() => remediationList(state), [state.remediations]); // eslint-disable-line react-hooks/exhaustive-deps
  const experiments = useMemo(() => experimentList(state), [state.chaos.experiments]); // eslint-disable-line react-hooks/exhaustive-deps
  const healing = useMemo(() => healingByNode(state), [state.remediations]); // eslint-disable-line react-hooks/exhaustive-deps
  const chaosOn = useMemo(() => chaosByNode(state), [state.chaos.experiments]); // eslint-disable-line react-hooks/exhaustive-deps
  const current = runningExperiment(state);
  const up = nodes.filter((n) => n.status === 'UP').length;

  const notify = useCallback((text: string, tone: 'ok' | 'bad' = 'ok') => {
    const id = ++toastSeq.current;
    setToasts((ts) => [...ts, { id, text, tone }].slice(-4));
    setTimeout(() => setToasts((ts) => ts.filter((t) => t.id !== id)), tone === 'bad' ? 7000 : 3500);
  }, []);

  const attempt = useCallback(async (what: Promise<unknown>, ok: string) => {
    try {
      await what;
      notify(ok);
      void fleet.refresh();
    } catch (e) {
      notify((e as Error).message, 'bad');
    }
  }, [notify, fleet]);

  const runFault = useCallback((fault: string, node?: string) =>
    void attempt(api.runFault(fault, node), `Injecting ${fault}${node ? ` into ${node}` : ' (target picked automatically)'}`), [api, attempt]);
  const gameday = useCallback(() => void attempt(api.gameday(), 'Game day started'), [api, attempt]);
  const abort = useCallback(() => void attempt(api.abort(), 'Aborted: reverting the fault'), [api, attempt]);

  useHotkey(
    useCallback((e: KeyboardEvent) => (e.ctrlKey || e.metaKey) && e.key.toLowerCase() === 'k', []),
    useCallback(() => setPalette((v) => !v), []),
  );
  useHotkey(
    useCallback((e: KeyboardEvent) => e.key === 'Escape' && !palette, [palette]),
    useCallback(() => setSelected(null), []),
  );

  const commands = useMemo<PaletteCommand[]>(() => {
    const out: PaletteCommand[] = [];
    if (state.chaos.enabled) {
      out.push({ id: 'gameday', group: 'Chaos', label: 'Run game day', hint: 'every fault, scored', tone: 'chaos', run: gameday });
      out.push({ id: 'abort', group: 'Chaos', label: 'Abort the running experiment', tone: 'bad', run: abort });
      for (const f of state.chaos.faults) {
        out.push({ id: `fault-${f.name}`, group: 'Chaos', label: `Inject ${f.name}`, hint: 'auto target', tone: 'chaos', run: () => runFault(f.name) });
      }
    }
    for (const n of nodes) {
      out.push({ id: `open-${n.name}`, group: 'Nodes', label: `Open ${n.name}`, hint: `${n.status} · ${n.ip}:${n.port}`, run: () => setSelected(n.name) });
    }
    if (state.chaos.enabled) {
      for (const n of nodes.filter((x) => isChaosTarget(state, x.name))) {
        for (const f of state.chaos.faults) {
          out.push({ id: `break-${n.name}-${f.name}`, group: 'Break a node', label: `${f.name} → ${n.name}`, tone: 'chaos', run: () => runFault(f.name, n.name) });
        }
      }
    }
    out.push({ id: 'register', group: 'Fleet', label: 'Register a node…', run: () => setRegister(true) });
    out.push({ id: 'refresh', group: 'Fleet', label: 'Refresh everything', run: () => void fleet.refresh() });
    out.push({ id: 'key', group: 'Fleet', label: 'Change API key…', run: () => setKeyDialog(true) });
    if (config) {
      out.push({ id: 'grafana', group: 'Open', label: 'Grafana', hint: config.grafana_url, run: () => window.open(config.grafana_url, '_blank', 'noopener') });
      out.push({ id: 'prom', group: 'Open', label: 'Prometheus', hint: config.prometheus_url, run: () => window.open(config.prometheus_url, '_blank', 'noopener') });
    }
    return out;
  }, [state, nodes, config, gameday, abort, runFault, fleet]);

  const needKey = fleet.connection === 'no-key' || fleet.connection === 'unauthorized';
  const sel = selected ? state.nodes[selected] : undefined;

  return (
    <div className="app">
      <TopBar
        connection={fleet.connection}
        up={up}
        total={nodes.length}
        summary={state.summary}
        gameday={state.chaos.gameday}
        now={now}
        grafanaUrl={config?.grafana_url}
        onPalette={() => setPalette(true)}
        onKey={() => setKeyDialog(true)}
      />

      <main className="grid">
        <section className="panel panel--map">
          <FleetMap
            nodes={nodes}
            healing={healing}
            chaos={chaosOn}
            fx={state.fx}
            probeSeq={state.probe.seq}
            probeInterval={config?.health_interval_seconds}
            metrics={metrics}
            selected={selected}
            now={now}
            onSelect={setSelected}
          />
        </section>
        <ActivityFeed items={state.feed} onSelectNode={setSelected} />
        <ChaosLab
          chaos={state.chaos}
          experiments={experiments}
          current={current}
          now={now}
          onRun={(f) => runFault(f)}
          onGameday={gameday}
          onAbort={abort}
          onSelectNode={setSelected}
        />
        <Remediations
          items={remediations}
          summary={state.summary}
          onApprove={(id) => void attempt(api.approve(id), `Approved ${id}`)}
          onReject={(id) => void attempt(api.reject(id), `Rejected ${id}`)}
          onSelectNode={setSelected}
        />
      </main>

      {sel && (
        <NodeDrawer
          node={sel}
          api={api}
          now={now}
          promUrl={config?.prometheus_url}
          faults={state.chaos.faults}
          canBreak={isChaosTarget(state, sel.name)}
          chaosBusy={state.chaos.busy}
          remediations={remediations.filter((r) => r.node === sel.name)}
          experiments={experiments.filter((e) => e.node === sel.name)}
          onBreak={runFault}
          onRemoved={() => setSelected(null)}
          onClose={() => setSelected(null)}
          notify={notify}
        />
      )}

      {palette && <CommandPalette commands={commands} onClose={() => setPalette(false)} />}
      {register && <RegisterDialog api={api} onDone={(t) => { notify(t); void fleet.refresh(); }} onClose={() => setRegister(false)} />}
      {(needKey || keyDialog) && (
        <KeyDialog
          initial={fleet.key}
          rejected={fleet.connection === 'unauthorized'}
          onSave={(k) => { fleet.setKey(k); setKeyDialog(false); }}
          onClose={needKey ? undefined : () => setKeyDialog(false)}
        />
      )}
      <Toasts toasts={toasts} />
    </div>
  );
}
