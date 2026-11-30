import { randomUUID } from 'node:crypto';
import { describe, expect, it } from 'vitest';

import { findSecretLeaks, redactValue } from './redact.js';

describe('Ergo Watch credential redaction', () => {
  it('masks JSON string values with or without whitespace after the colon', () => {
    const clientSecret = randomUUID();
    const password = randomUUID();
    const input = `{"client_secret": "${clientSecret}","password":"${password}","name":"kept"}`;
    const expected = '{"client_secret": "[redacted]","password":"[redacted]","name":"kept"}';

    expect(findSecretLeaks(input)).toEqual([
      `"client_secret": "${clientSecret}"`,
      `"password":"${password}"`,
    ]);
    expect(redactValue(input)).toBe(expected);
    expect(findSecretLeaks(expected)).toEqual([]);
    expect(redactValue(expected)).toBe(expected);
  });

  it('consumes the whole escaped value inside a diagnostic fragment', () => {
    const value = JSON.stringify([randomUUID(), randomUUID()].join('"\\\n'));
    const input = `detail: {"API-KEY" : ${value},"empty":{"password":""}} done`;
    const expected = 'detail: {"API-KEY" : "[redacted]","empty":{"password":""}} done';

    expect(redactValue(input)).toBe(expected);
    expect(findSecretLeaks(expected)).toEqual([]);
  });

  it('retains the existing non-JSON replacements', () => {
    const value = randomUUID();
    const hex = value.replaceAll('-', '');
    const input = `token=${value} Bearer ${value} https://example.invalid/path /tmp/sample ${hex}`;

    expect(redactValue(input)).toBe('[redacted] [redacted] [url] [path] [hex]');
  });
});
