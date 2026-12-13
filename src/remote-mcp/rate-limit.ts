/**
 * 種類ごとの 1 分あたり回数制限 (固定窓、メモリのみ)。利用者は本人 1 人なので種類単位で数える。
 *
 * @implements SPEC-EX-REMOTE-MCP-DUET
 */

const WINDOW_MS = 60_000;

export class RateLimiter<K extends string> {
  private readonly windows = new Map<K, { startedAt: number; count: number }>();

  constructor(private readonly limits: Record<K, number>, private readonly now: () => number = Date.now) {}

  /** 1 回分を数える。上限を超えていれば false (数えない)。 */
  take(kind: K): boolean {
    const now = this.now();
    const current = this.windows.get(kind);
    if (!current || now - current.startedAt >= WINDOW_MS) {
      this.windows.set(kind, { startedAt: now, count: 1 });
      return true;
    }
    if (current.count >= this.limits[kind]) return false;
    current.count += 1;
    return true;
  }
}
