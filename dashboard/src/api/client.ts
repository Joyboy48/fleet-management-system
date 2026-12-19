import type {
  ChaosStatus, CommandResult, FleetNode, Remediation, RemediationList, UiConfig,
} from './types';

export class ApiError extends Error {
  constructor(public readonly status: number, message: string) {
    super(message);
    this.name = 'ApiError';
  }
}

interface RequestOptions {
  body?: unknown;
  // Statuses whose JSON body is still a result (e.g. /command reports a
  // failed SSH run with 502 and the output).
  accept?: number[];
}

export type Api = ReturnType<typeof createApi>;

// Same origin as the controller, which serves this UI; in development Vite
// proxies these paths to it.
export function createApi(getKey: () => string) {
  async function request<T>(method: string, path: string, opts: RequestOptions = {}): Promise<T> {
    const headers: Record<string, string> = { 'X-API-Key': getKey() };
    if (opts.body !== undefined) headers['Content-Type'] = 'application/json';
    const res = await fetch(path, {
      method,
      headers,
      body: opts.body !== undefined ? JSON.stringify(opts.body) : undefined,
      cache: 'no-store',
    });
    const text = await res.text();
    let data: unknown = null;
    try {
      data = text ? JSON.parse(text) : null;
    } catch {
      data = null;
    }
    if (!res.ok && !opts.accept?.includes(res.status)) {
      const msg = (data as { error?: string } | null)?.error ?? `HTTP ${res.status}`;
      throw new ApiError(res.status, msg);
    }
    return data as T;
  }

  const enc = encodeURIComponent;
  return {
    uiConfig: () => request<UiConfig>('GET', '/ui/config'),
    nodes: () => request<FleetNode[]>('GET', '/nodes'),
    remediations: (limit = 100) => request<RemediationList>('GET', `/remediations?limit=${limit}`),
    chaos: () => request<ChaosStatus>('GET', '/chaos'),

    register: (name: string, ip: string, port: number) =>
      request<{ name: string; port: number }>('POST', '/register', { body: { name, ip, port } }),
    removeNode: (name: string) => request<unknown>('DELETE', `/nodes/${enc(name)}`),
    command: (node: string, user: string, command: string) =>
      request<CommandResult>('POST', '/command', { body: { node, user, command }, accept: [502, 504] }),

    approve: (id: string) => request<Remediation>('POST', `/remediations/${enc(id)}/approve`),
    reject: (id: string) => request<Remediation>('POST', `/remediations/${enc(id)}/reject`, { body: {} }),

    runFault: (fault: string, node?: string) =>
      request<{ id: string }>('POST', '/chaos/experiments', { body: node ? { fault, node } : { fault } }),
    gameday: () => request<{ id: string }>('POST', '/chaos/gameday'),
    abort: () => request<{ aborted: boolean }>('POST', '/chaos/abort'),
  };
}
