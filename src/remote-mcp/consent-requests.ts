/**
 * 同意画面を出してから本人が承認するまでの、検証済み認可要求を保持する (メモリのみ、10 分)。
 *
 * 同意 form の hidden 値はこの要求 id だけ。id は本人の email に束縛し、1 回で消費する
 * (別人・再送の承認を通さない。CSRF 対策も兼ねる)。
 *
 * @implements SPEC-EX-REMOTE-MCP-DUET
 */

import { randomToken } from './secrets.js';

const TTL_MS = 10 * 60_000;
const MAX_PENDING = 32;

export interface ValidatedAuthorizeRequest {
  clientId: string;
  redirectUri: string;
  state: string | null;
  codeChallenge: string;
  scopes: string[];
  resource: string;
}

interface Entry {
  email: string;
  request: ValidatedAuthorizeRequest;
  expiresAt: number;
}

export class ConsentRequests {
  private readonly entries = new Map<string, Entry>();

  constructor(private readonly now: () => number = Date.now) {}

  put(email: string, request: ValidatedAuthorizeRequest): string {
    const now = this.now();
    for (const [id, entry] of this.entries) {
      if (entry.expiresAt < now) this.entries.delete(id);
    }
    while (this.entries.size >= MAX_PENDING) {
      const oldest = this.entries.keys().next().value;
      if (oldest === undefined) break;
      this.entries.delete(oldest);
    }
    const id = randomToken('consent_', 24);
    this.entries.set(id, { email, request, expiresAt: now + TTL_MS });
    return id;
  }

  take(id: string, email: string): ValidatedAuthorizeRequest | null {
    const entry = this.entries.get(id);
    if (!entry) return null;
    this.entries.delete(id);
    if (entry.expiresAt < this.now() || entry.email !== email) return null;
    return entry.request;
  }
}
