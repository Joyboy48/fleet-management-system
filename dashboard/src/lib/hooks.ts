import { useEffect, useState } from 'react';

// Re-renders every `everyMs`, for clocks and "since" counters.
export function useNow(everyMs = 1000): number {
  const [now, setNow] = useState(() => Date.now());
  useEffect(() => {
    const t = setInterval(() => setNow(Date.now()), everyMs);
    return () => clearInterval(t);
  }, [everyMs]);
  return now;
}

export function useHotkey(match: (e: KeyboardEvent) => boolean, handler: () => void): void {
  useEffect(() => {
    const onKey = (e: KeyboardEvent) => {
      if (match(e)) {
        e.preventDefault();
        handler();
      }
    };
    window.addEventListener('keydown', onKey);
    return () => window.removeEventListener('keydown', onKey);
  }, [match, handler]);
}
