import { useState, type FormEvent, type ReactNode } from 'react';
import type { Api } from '../api/client';

function Modal({ title, children, onClose }: { title: string; children: ReactNode; onClose?: () => void }) {
  return (
    <div className="overlay" onMouseDown={onClose}>
      <div className="modal" role="dialog" aria-label={title} onMouseDown={(e) => e.stopPropagation()}
           onKeyDown={(e) => e.key === 'Escape' && onClose?.()}>
        <h2>{title}</h2>
        {children}
      </div>
    </div>
  );
}

export function KeyDialog({ initial, rejected, onSave, onClose }: {
  initial: string;
  rejected: boolean;
  onSave: (key: string) => void;
  onClose?: () => void;
}) {
  const [key, setKey] = useState(initial);
  function submit(e: FormEvent) {
    e.preventDefault();
    if (key.trim()) onSave(key.trim());
  }
  return (
    <Modal title="Connect to the controller" onClose={onClose}>
      <form onSubmit={submit} className="form">
        {rejected && <p className="alert">That key was rejected (or too many failed attempts: wait a minute).</p>}
        <label>
          API key
          <input type="password" value={key} onChange={(e) => setKey(e.target.value)} autoFocus
                 autoComplete="off" spellCheck={false} placeholder="paste the key" />
        </label>
        <p className="muted small">
          Demo: <code>docker compose exec controller cat /secrets/api_key</code>. Bare metal:{' '}
          <code>controller/data/.api_key</code>. Kept in this tab only (sessionStorage).
        </p>
        <div className="form-actions">
          {onClose && <button type="button" className="btn btn--ghost" onClick={onClose}>Cancel</button>}
          <button className="btn btn--primary" disabled={!key.trim()}>Connect</button>
        </div>
      </form>
    </Modal>
  );
}

export function RegisterDialog({ api, onDone, onClose }: {
  api: Api;
  onDone: (text: string) => void;
  onClose: () => void;
}) {
  const [name, setName] = useState('');
  const [ip, setIp] = useState('');
  const [port, setPort] = useState('9100');
  const [error, setError] = useState('');
  const [busy, setBusy] = useState(false);

  async function submit(e: FormEvent) {
    e.preventDefault();
    setBusy(true);
    setError('');
    try {
      const r = await api.register(name.trim(), ip.trim(), Number(port));
      onDone(`${r.name} registered on port ${r.port}`);
      onClose();
    } catch (err) {
      setError((err as Error).message);
    } finally {
      setBusy(false);
    }
  }

  return (
    <Modal title="Register a node" onClose={onClose}>
      <form onSubmit={submit} className="form">
        {error && <p className="alert">{error}</p>}
        <label>Name<input value={name} onChange={(e) => setName(e.target.value)} placeholder="node6" autoFocus required /></label>
        <div className="form-row">
          <label>Host or IP<input value={ip} onChange={(e) => setIp(e.target.value)} placeholder="10.0.0.12" required /></label>
          <label className="narrow">Exporter port<input value={port} onChange={(e) => setPort(e.target.value)} inputMode="numeric" required /></label>
        </div>
        <p className="muted small">The node must run node_exporter. The controller probes it right away and Prometheus starts scraping it.</p>
        <div className="form-actions">
          <button type="button" className="btn btn--ghost" onClick={onClose}>Cancel</button>
          <button className="btn btn--primary" disabled={busy || !name || !ip}>Register</button>
        </div>
      </form>
    </Modal>
  );
}

export interface Toast {
  id: number;
  text: string;
  tone: 'ok' | 'bad';
}

export function Toasts({ toasts }: { toasts: Toast[] }) {
  return (
    <div className="toasts" aria-live="assertive">
      {toasts.map((t) => <div key={t.id} className={`toast toast--${t.tone}`}>{t.text}</div>)}
    </div>
  );
}
