/**
 * 停止・再起動の 2 段階確認に使う確認 token (メモリのみ)。
 *
 * 1 回目の呼び出しで (主体, サービス, 操作) に束縛した token を発行し、2 回目にその token が
 * 付いたときだけ実行する。60 秒・1 回限り。人の在席の証明ではなく、取り違えと 1 発実行を防ぐもの。
 *
 * @implements SPEC-EX-REMOTE-MCP-DUET
 */

import { randomToken } from './secrets.js';

const DEFAULT_TTL_MS = 60_000;
const MAX_PENDING = 64;

interface Pending {
  subject: string;
  code: string;
  action: string;
  expiresAt: number;
}

export class ConfirmTokens {
  private readonly pending = new Map<string, Pending>();

  constructor(private readonly now: () => number = Date.now, private readonly ttlMs = DEFAULT_TTL_MS) {}

  issue(subject: string, code: string, action: string): { token: string; expiresInSec: number } {
    this.sweep();
    // 上限を超えたら古いものから捨てる (メモリを有限に保つ)。
    while (this.pending.size >= MAX_PENDING) {
      const oldest = this.pending.keys().next().value;
      if (oldest === undefined) break;
      this.pending.delete(oldest);
    }
    const token = randomToken('cfm_', 16);
    this.pending.set(token, { subject, code, action, expiresAt: this.now() + this.ttlMs });
    return { token, expiresInSec: Math.round(this.ttlMs / 1000) };
  }

  /** token を消費する。主体・サービス・操作が一致し、期限内のときだけ true。 */
  consume(token: string, subject: string, code: string, action: string): boolean {
    const entry = this.pending.get(token);
    if (!entry) return false;
    this.pending.delete(token);
    return entry.expiresAt >= this.now() && entry.subject === subject && entry.code === code && entry.action === action;
  }

  private sweep(): void {
    const now = this.now();
    for (const [token, entry] of this.pending) {
      if (entry.expiresAt < now) this.pending.delete(token);
    }
  }
}
