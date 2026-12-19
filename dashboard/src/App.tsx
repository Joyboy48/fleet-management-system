import { useCallback, useMemo, useRef, useState } from 'react';
import { ActivityFeed, ActivityFilter, type Filter } from './components/ActivityFeed';
import { ChaosLab } from './components/ChaosLab';
import { CommandPalette, type PaletteCommand } from './components/CommandPalette';
import { KeyDialog, RegisterDialog, Toasts, type Toast } from './components/Dialogs';
import { Incidents } from './components/Incidents';
import { NodeDrawer } from './components/NodeDrawer';
import { Rack } from './components/Rack';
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
  const [logFilter, setLogFilter] = useState<Filter>('all');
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
    void attempt(api.runFault(fault, node), `Running ${fault} on ${node ?? 'a healthy node'}`), [api, attempt]);
  const gameday = useCallback(() => void attempt(api.gameday(), 'Game day started: every fault runs once, each on a different node'), [api, attempt]);
  const stop = useCallback(() => void attempt(api.abort(), 'Stopped. The fault is being removed.'), [api, attempt]);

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
    for (const n of nodes) {
      out.push({ id: `open-${n.name}`, group: 'Nodes', label: `Open ${n.name}`, hint: `${n.ip}:${n.port}`, run: () => setSelected(n.name) });
    }
    if (state.chaos.enabled) {
      out.push({ id: 'gameday', group: 'Chaos experiments', label: 'Run game day', hint: 'every fault once', tone: 'chaos', run: gameday });
      out.push({ id: 'stop', group: 'Chaos experiments', label: 'Stop the running experiment', tone: 'bad', run: stop });
      for (const f of state.chaos.faults) {
        out.push({ id: `fault-${f.name}`, group: 'Chaos experiments', label: `Run ${f.name}`, hint: 'breaks a healthy node', tone: 'chaos', run: () => runFault(f.name) });
      }
      for (const n of nodes.filter((x) => isChaosTarget(state, x.name))) {
        for (const f of state.chaos.faults) {
          out.push({ id: `break-${n.name}-${f.name}`, group: 'Chaos experiments', label: `Run ${f.name} on ${n.name}`, hint: `break ${n.name}`, tone: 'chaos', run: () => runFault(f.name, n.name) });
        }
      }
    }
    out.push({ id: 'register', group: 'Fleet', label: 'Add a node', run: () => setRegister(true) });
    out.push({ id: 'refresh', group: 'Fleet', label: 'Reload everything', run: () => void fleet.refresh() });
    out.push({ id: 'key', group: 'Fleet', label: 'Change API key', run: () => setKeyDialog(true) });
    if (config) {
      out.push({ id: 'grafana', group: 'Open', label: 'Grafana', hint: config.grafana_url, run: () => window.open(config.grafana_url, '_blank', 'noopener') });
      out.push({ id: 'prom', group: 'Open', label: 'Prometheus', hint: config.prometheus_url, run: () => window.open(config.prometheus_url, '_blank', 'noopener') });
    }
    return out;
  }, [state, nodes, config, gameday, stop, runFault, fleet]);

  const needKey = fleet.connection === 'no-key' || fleet.connection === 'unauthorized';
  const sel = selected ? state.nodes[selected] : undefined;

  return (
    <div className="app">
      <TopBar
        connection={fleet.connection}
        up={up}
        down={nodes.filter((n) => n.status === 'DOWN').length}
        total={nodes.length}
        fixing={Object.keys(healing).length}
        summary={state.summary}
        grafanaUrl={config?.grafana_url}
        onPalette={() => setPalette(true)}
        onKey={() => setKeyDialog(true)}
      />

      <main className="page">
        <section className="region region--rack" aria-labelledby="h-rack">
          <div className="region-head">
            <h2 id="h-rack">Rack</h2>
            <p>{config ? `Probed every ${config.health_interval_seconds}s. Select a node for its terminal and metrics.` : 'Select a node for its terminal and metrics.'}</p>
          </div>
          <Rack
            nodes={nodes}
            healing={healing}
            chaos={chaosOn}
            fx={state.fx}
            probeSeq={state.probe.seq}
            metrics={metrics}
            selected={selected}
            now={now}
            onSelect={setSelected}
            onRegister={() => setRegister(true)}
          />
        </section>

        <section className="region region--incidents" aria-labelledby="h-incidents">
          <div className="region-head">
            <h2 id="h-incidents">Incidents</h2>
            <p>Failures and the runbooks that fixed them.</p>
          </div>
          <Incidents
            items={remediations}
            summary={state.summary}
            onApprove={(id) => void attempt(api.approve(id), 'Approved. The runbook is running.')}
            onReject={(id) => void attempt(api.reject(id), 'Rejected. Nothing will run.')}
            onSelectNode={setSelected}
          />
        </section>

        <section className="region region--chaos" aria-labelledby="h-chaos">
          <div className="region-head">
            <h2 id="h-chaos">Chaos experiments</h2>
            <span className="spacer" />
            {state.chaos.enabled && (
              state.chaos.busy
                ? <button className="btn btn--stop" onClick={stop}>Stop experiment</button>
                : <button className="btn btn--primary" onClick={gameday}>Run game day</button>
            )}
          </div>
          <ChaosLab
            chaos={state.chaos}
            experiments={experiments}
            current={current}
            now={now}
            onRun={(f) => runFault(f)}
            onSelectNode={setSelected}
          />
        </section>

        <section className="region region--log" aria-labelledby="h-log">
          <div className="region-head">
            <h2 id="h-log">Activity</h2>
            <span className="spacer" />
            <ActivityFilter value={logFilter} onChange={setLogFilter} />
          </div>
          <ActivityFeed items={state.feed} filter={logFilter} onSelectNode={setSelected} />
        </section>
      </main>

      {sel && (
        <>
          <div className="scrim" onClick={() => setSelected(null)} aria-hidden />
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
        </>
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
