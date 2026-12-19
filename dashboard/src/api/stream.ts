import { SseParser } from './sse';

export type StreamStatus = 'connecting' | 'live' | 'reconnecting' | 'unauthorized';

export interface StreamHandlers {
  getKey: () => string;
  onEvent: (type: string, data: unknown) => void;
  onStatus: (status: StreamStatus) => void;
  // The caller should (re-)fetch its snapshot now. Called on every (re)connect,
  // once the stream is subscribed, so snapshot and stream overlap and nothing
  // published in between is lost; and when the server says events were missed.
  onResync: () => void;
}

const MAX_BACKOFF_MS = 15_000;

// Opens GET /events and keeps it open: reconnects with backoff, resumes
// from the last event id. Returns a function that closes it for good.
export function openEventStream(h: StreamHandlers): () => void {
  let stopped = false;
  let controller: AbortController | null = null;
  let lastId: string | undefined;
  let retryMs = 3000;
  let failures = 0;

  const sleep = (ms: number) => new Promise((resolve) => setTimeout(resolve, ms));

  let waitAtLeastMs = 0;   // from Retry-After

  async function connectOnce(): Promise<'unauthorized' | 'ended'> {
    controller = new AbortController();
    const headers: Record<string, string> = { 'X-API-Key': h.getKey() };
    if (lastId) headers['Last-Event-ID'] = lastId;
    const res = await fetch('/events', { headers, signal: controller.signal, cache: 'no-store' });
    // Only a wrong key is final. 429 (a brute-force lockout of this IP, which
    // expires) and 503 (too many streams) are retried after Retry-After.
    if (res.status === 401) return 'unauthorized';
    if (!res.ok || !res.body) {
      waitAtLeastMs = (Number(res.headers.get('Retry-After')) || 0) * 1000;
      throw new Error(`HTTP ${res.status}`);
    }

    const reader = res.body.pipeThrough(new TextDecoderStream()).getReader();
    const parser = new SseParser();
    try {
      for (;;) {
        const { value, done } = await reader.read();
        if (done || stopped) return 'ended';
        for (const msg of parser.feed(value)) {
          if (parser.retry) retryMs = parser.retry;
          if (msg.id) lastId = msg.id;
          if (msg.event === 'hello') {
            h.onStatus('live');
            h.onResync();   // subscribed: now a snapshot can't miss anything
            failures = 0;
            continue;
          }
          if (msg.event === 'resync') {
            h.onResync();
            continue;
          }
          let data: unknown;
          try {
            data = JSON.parse(msg.data);
          } catch {
            continue;
          }
          h.onEvent(msg.event, data);
        }
      }
    } finally {
      reader.releaseLock();
    }
  }

  void (async () => {
    h.onStatus('connecting');
    while (!stopped) {
      try {
        if ((await connectOnce()) === 'unauthorized') {
          h.onStatus('unauthorized');
          return;
        }
      } catch {
        if (stopped) return;
      }
      if (stopped) return;
      failures += 1;
      h.onStatus('reconnecting');
      const backoff = Math.min(retryMs * 2 ** Math.min(failures - 1, 4), MAX_BACKOFF_MS);
      await sleep(Math.max(backoff, Math.min(waitAtLeastMs, 120_000)));
      waitAtLeastMs = 0;
    }
  })();

  return () => {
    stopped = true;
    controller?.abort();
  };
}
