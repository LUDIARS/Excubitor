/**
 * リモート MCP の OAuth scope。ツールの種類ごとに 1 つ。
 *
 * @implements SPEC-EX-REMOTE-MCP-DUET
 */

export const SCOPES = {
  read: 'excubitor.read',
  control: 'excubitor.control',
  spawn: 'excubitor.spawn',
} as const;

export type ScopeKind = keyof typeof SCOPES;

export const ALL_SCOPES: readonly string[] = Object.values(SCOPES);

/**
 * 要求された scope 文字列を検証する。省略時は全 scope。知らない scope が混ざれば null。
 */
export function parseRequestedScopes(raw: string | null | undefined): string[] | null {
  if (raw == null || raw.trim() === '') return [...ALL_SCOPES];
  const requested = [...new Set(raw.trim().split(/\s+/))];
  return requested.every((scope) => ALL_SCOPES.includes(scope)) ? requested : null;
}

export function hasScope(granted: readonly string[], kind: ScopeKind): boolean {
  return granted.includes(SCOPES[kind]);
}
