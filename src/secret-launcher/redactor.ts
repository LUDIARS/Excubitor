import { StringDecoder } from 'node:string_decoder';
import { Transform } from 'node:stream';

export const REDACTED = '[REDACTED]';

export interface Redactor {
  redact(text: string): string;
  /** A transform that masks secrets even when one is split across chunks. */
  stream(): Transform;
}

/**
 * Masks every occurrence of the given secret values. Applied to the launched
 * program's stdout/stderr and to the launcher's own messages, so a program that
 * echoes its configuration cannot put a password into a log.
 */
export function createRedactor(secrets: readonly string[]): Redactor {
  const values = [...new Set(secrets.filter((value) => typeof value === 'string' && value.length > 0))]
    .sort((a, b) => b.length - a.length);

  const redact = (text: string): string => {
    let out = String(text);
    for (const value of values) out = out.split(value).join(REDACTED);
    return out;
  };

  /** Length of the longest suffix of text that is a prefix of some secret (held back until more arrives). */
  const pendingTail = (text: string): number => {
    const longest = values.length ? (values[0]?.length ?? 1) - 1 : 0;
    for (let size = Math.min(longest, text.length); size > 0; size -= 1) {
      const tail = text.slice(text.length - size);
      if (values.some((value) => value.startsWith(tail))) return size;
    }
    return 0;
  };

  const stream = (): Transform => {
    const decoder = new StringDecoder('utf8');
    let carry = '';
    return new Transform({
      transform(chunk: Buffer, _encoding, done) {
        const text = redact(carry + decoder.write(chunk));
        const keep = pendingTail(text);
        carry = text.slice(text.length - keep);
        done(null, text.slice(0, text.length - keep));
      },
      flush(done) {
        const rest = redact(carry + decoder.end());
        carry = '';
        done(null, rest);
      },
    });
  };

  return { redact, stream };
}
