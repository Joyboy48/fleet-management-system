import { useCallback, useEffect, useMemo, useReducer, useRef, useState } from 'react';
import { ApiError, createApi, type Api } from '../api/client';
import { openEventStream, type StreamStatus } from '../api/stream';
import type { UiConfig } from '../api/types';
import { initialState, reducer, type FleetState } from './fleet';

export type Connection = StreamStatus | 'polling' | 'no-key';

const KEY_STORAGE = 'fleet_api_key';   // sessionStorage: gone when the tab closes
const POLL_MS = 3000;
const REFRESH_MS = 30_000;             // full re-sync even while live, to self-correct drift

export function loadKey(): string {
  try {
    return sessionStorage.getItem(KEY_STORAGE) ?? '';
  } catch {
    return '';
  }
}

function storeKey(key: string): void {
  try {
    if (key) sessionStorage.setItem(KEY_STORAGE, key);
    else sessionStorage.removeItem(KEY_STORAGE);
  } catch {
    // storage disabled: the key lives in memory only
  }
}

export interface Fleet {
  state: FleetState;
  connection: Connection;
  config: UiConfig | null;
  api: Api;
  key: string;
  setKey: (key: string) => void;
  refresh: () => Promise<void>;
}

export function useFleet(): Fleet {
  const [state, dispatch] = useReducer(reducer, initialState);
  const [key, setKeyState] = useState(loadKey);
  const [stream, setStream] = useState<StreamStatus>('connecting');
  const [authFailed, setAuthFailed] = useState(false);
  const [config, setConfig] = useState<UiConfig | null>(null);
  // Bumped on every key entry, so re-entering the same key reconnects too.
  const [epoch, setEpoch] = useState(0);

  const keyRef = useRef(key);
  keyRef.current = key;
  const api = useMemo(() => createApi(() => keyRef.current), []);

  const setKey = useCallback((k: string) => {
    storeKey(k.trim());
    setAuthFailed(false);
    setKeyState(k.trim());
    setEpoch((e) => e + 1);
  }, []);

  // Live events received so far. A snapshot whose requests overlapped with
  // an event may be older than that event (the two travel on different
  // connections), and applying it would briefly roll the view back.
  const eventsSeen = useRef(0);

  const refresh = useCallback(async () => {
    for (let attempt = 1; ; attempt++) {
      if (!keyRef.current) return;
      const before = eventsSeen.current;
      const [nodes, remediations, chaos] = await Promise.allSettled([api.nodes(), api.remediations(100), api.chaos()]);
      const failed = (code: number) =>
        [nodes, remediations, chaos].some((r) => r.status === 'rejected' && r.reason instanceof ApiError && r.reason.status === code);
      if (failed(401)) {
        setAuthFailed(true);
        return;
      }
      if (failed(429)) return;   // locked out for a while: the next poll tries again
      // Events arrived meanwhile: they are already applied, and this snapshot
      // may predate them. Take a fresh one (the last try is applied anyway).
      if (eventsSeen.current !== before && attempt < 3) {
        await new Promise((resolve) => setTimeout(resolve, 150 * attempt));
        continue;
      }
      applySnapshot(nodes, remediations, chaos);
      return;
    }
  }, [api]); // eslint-disable-line react-hooks/exhaustive-deps

  function applySnapshot(
    nodes: PromiseSettledResult<Awaited<ReturnType<Api['nodes']>>>,
    remediations: PromiseSettledResult<Awaited<ReturnType<Api['remediations']>>>,
    chaos: PromiseSettledResult<Awaited<ReturnType<Api['chaos']>>>,
  ) {
    dispatch({
      type: 'snapshot',
      now: Date.now(),
      nodes: nodes.status === 'fulfilled' ? nodes.value : undefined,
      remediations: remediations.status === 'fulfilled' ? remediations.value : undefined,
      chaos: chaos.status === 'fulfilled' ? chaos.value : undefined,
    });
  }

  // Snapshot + live stream, restarted whenever the key changes. The first
  // snapshot paints the page right away; the stream asks for another once it
  // is subscribed (onResync), which closes the gap between the two.
  useEffect(() => {
    if (!key) return;
    void refresh();
    api.uiConfig().then(setConfig, () => setConfig(null));
    return openEventStream({
      getKey: () => keyRef.current,
      onEvent: (event, data) => {
        eventsSeen.current += 1;
        dispatch({ type: 'event', event, data, now: Date.now() });
      },
      onStatus: (s) => {
        setStream(s);
        if (s === 'unauthorized') setAuthFailed(true);
      },
      onResync: () => void refresh(),
    });
  }, [key, epoch, api, refresh]);

  // Not streaming: poll, so the view keeps moving.
  const live = stream === 'live';
  useEffect(() => {
    if (!key || authFailed) return;
    const t = setInterval(() => void refresh(), live ? REFRESH_MS : POLL_MS);
    return () => clearInterval(t);
  }, [key, live, authFailed, refresh]);

  // Expire finished visual effects.
  useEffect(() => {
    const t = setInterval(() => dispatch({ type: 'gc', now: Date.now() }), 1000);
    return () => clearInterval(t);
  }, []);

  let connection: Connection;
  if (!key) connection = 'no-key';
  else if (authFailed) connection = 'unauthorized';
  else if (stream === 'live') connection = 'live';
  else if (state.ready && stream === 'reconnecting') connection = 'polling';
  else connection = stream;

  return { state, connection, config, api, key, setKey, refresh };
}
