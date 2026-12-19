import { describe, expect, it } from 'vitest';
import { SseParser } from './sse';

describe('SseParser', () => {
  it('parses events with id, type and data', () => {
    const p = new SseParser();
    const out = p.feed('retry: 3000\nevent: hello\ndata: {"last_id":4}\n\nid: 5\nevent: node\ndata: {"a":1}\n\n');
    expect(p.retry).toBe(3000);
    expect(out).toEqual([
      { id: undefined, event: 'hello', data: '{"last_id":4}' },
      { id: '5', event: 'node', data: '{"a":1}' },
    ]);
  });

  it('handles chunks split anywhere, including inside CRLF', () => {
    const text = 'id: 1\r\nevent: probe\r\ndata: {"up":5}\r\n\r\nid: 2\r\nevent: x\r\ndata: y\r\n\r\n';
    for (let cut = 1; cut < text.length; cut++) {
      const p = new SseParser();
      const out = [...p.feed(text.slice(0, cut)), ...p.feed(text.slice(cut))];
      expect(out.map((m) => m.id), `cut at ${cut}`).toEqual(['1', '2']);
      expect(out[0]?.data).toBe('{"up":5}');
    }
  });

  it('joins multi-line data and ignores comments', () => {
    const p = new SseParser();
    expect(p.feed(': keep-alive\n\nevent: x\ndata: a\ndata: b\n\n')).toEqual([{ id: undefined, event: 'x', data: 'a\nb' }]);
  });

  it('defaults the type to message and skips events without data', () => {
    const p = new SseParser();
    expect(p.feed('event: empty\n\ndata:no-space\n\n')).toEqual([{ id: undefined, event: 'message', data: 'no-space' }]);
  });
});
