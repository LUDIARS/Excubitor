/**
 * リモート MCP の OAuth 状態 (認可 code / access token / refresh token / 停止スイッチ) を SQLite に置く。
 *
 * - token と code は hash だけを保存する。
 * - refresh token は 1 回限り (rotation)。使用済みの refresh token が再び来たら、同じ系列
 *   (family) の token をすべて失効させる (盗用の検知)。
 * - 停止スイッチ (`disabled`) は CLI (ctl.ts) が同じ DB に書く。
 *
 * Ex 本体の DB (`data/excubitor.sqlite`) とは分ける: 公開面の資格情報を管理 DB に混ぜない。
 *
 * @implements SPEC-EX-REMOTE-MCP-DUET
 */

import Database from 'better-sqlite3';
import { mkdirSync } from 'node:fs';
import { dirname } from 'node:path';

import { hashToken, randomToken } from './secrets.js';

export const ACCESS_TOKEN_PREFIX = 'exrm_at_';
export const REFRESH_TOKEN_PREFIX = 'exrm_rt_';
const CODE_PREFIX = 'exrm_ac_';
const CODE_TTL_MS = 60_000;

export interface AuthorizationGrant {
  clientId: string;
  redirectUri: string;
  codeChallenge: string;
  scopes: string[];
  subject: string;
  resource: string;
}

export interface IssuedTokens {
  accessToken: string;
  refreshToken: string;
  expiresInSec: number;
  scopes: string[];
}

export interface AccessTokenInfo {
  subject: string;
  scopes: string[];
  resource: string;
  familyId: string;
  clientId: string;
}

export type RefreshResult =
  | { ok: true; tokens: IssuedTokens }
  | { ok: false; reason: 'unknown' | 'expired' | 'revoked' | 'reused' | 'client_mismatch' };

export interface TokenStoreOptions {
  accessTtlSec: number;
  refreshTtlSec: number;
  now?: () => number;
}

interface TokenRow {
  family_id: string;
  client_id: string;
  subject: string;
  scopes: string;
  resource: string;
  expires_at: number;
  revoked_at: number | null;
  used_at: number | null;
}

export class TokenStore {
  private readonly db: Database.Database;
  private readonly now: () => number;

  constructor(path: string, private readonly options: TokenStoreOptions) {
    if (path !== ':memory:') mkdirSync(dirname(path), { recursive: true });
    this.db = new Database(path);
    this.db.pragma('journal_mode = WAL');
    this.now = options.now ?? Date.now;
    this.migrate();
  }

  close(): void {
    this.db.close();
  }

  private migrate(): void {
    this.db.exec(`
      CREATE TABLE IF NOT EXISTS auth_codes (
        code_hash TEXT PRIMARY KEY,
        client_id TEXT NOT NULL,
        redirect_uri TEXT NOT NULL,
        code_challenge TEXT NOT NULL,
        scopes TEXT NOT NULL,
        subject TEXT NOT NULL,
        resource TEXT NOT NULL,
        expires_at INTEGER NOT NULL,
        used_at INTEGER
      );
      CREATE TABLE IF NOT EXISTS tokens (
        token_hash TEXT PRIMARY KEY,
        kind TEXT NOT NULL CHECK (kind IN ('access', 'refresh')),
        family_id TEXT NOT NULL,
        client_id TEXT NOT NULL,
        subject TEXT NOT NULL,
        scopes TEXT NOT NULL,
        resource TEXT NOT NULL,
        expires_at INTEGER NOT NULL,
        revoked_at INTEGER,
        used_at INTEGER,
        created_at INTEGER NOT NULL
      );
      CREATE INDEX IF NOT EXISTS tokens_family ON tokens (family_id);
      CREATE TABLE IF NOT EXISTS settings (
        key TEXT PRIMARY KEY,
        value TEXT NOT NULL
      );
    `);
  }

  // ── 認可 code ──────────────────────────────────────────────

  issueAuthorizationCode(grant: AuthorizationGrant): string {
    const code = randomToken(CODE_PREFIX);
    this.db.prepare(`
      INSERT INTO auth_codes (code_hash, client_id, redirect_uri, code_challenge, scopes, subject, resource, expires_at)
      VALUES (?, ?, ?, ?, ?, ?, ?, ?)
    `).run(
      hashToken(code), grant.clientId, grant.redirectUri, grant.codeChallenge,
      grant.scopes.join(' '), grant.subject, grant.resource, this.now() + CODE_TTL_MS,
    );
    return code;
  }

  /** code を 1 回だけ消費する。期限切れ・使用済み・未知は null。 */
  consumeAuthorizationCode(code: string): AuthorizationGrant | null {
    const hash = hashToken(code);
    const consume = this.db.transaction((): AuthorizationGrant | null => {
      const row = this.db.prepare(`SELECT * FROM auth_codes WHERE code_hash = ?`).get(hash) as
        | (Omit<TokenRow, 'family_id' | 'revoked_at'> & { redirect_uri: string; code_challenge: string })
        | undefined;
      if (!row || row.used_at != null || row.expires_at < this.now()) return null;
      this.db.prepare(`UPDATE auth_codes SET used_at = ? WHERE code_hash = ?`).run(this.now(), hash);
      return {
        clientId: row.client_id,
        redirectUri: row.redirect_uri,
        codeChallenge: row.code_challenge,
        scopes: row.scopes.split(' ').filter(Boolean),
        subject: row.subject,
        resource: row.resource,
      };
    });
    return consume();
  }

  // ── token ─────────────────────────────────────────────────

  /** 新しい系列で access + refresh を発行する (認可 code の交換時)。 */
  issueTokens(grant: Pick<AuthorizationGrant, 'clientId' | 'scopes' | 'subject' | 'resource'>): IssuedTokens {
    return this.issueInFamily(randomToken('fam_', 16), grant);
  }

  private issueInFamily(
    familyId: string,
    grant: Pick<AuthorizationGrant, 'clientId' | 'scopes' | 'subject' | 'resource'>,
  ): IssuedTokens {
    const accessToken = randomToken(ACCESS_TOKEN_PREFIX);
    const refreshToken = randomToken(REFRESH_TOKEN_PREFIX);
    const now = this.now();
    const insert = this.db.prepare(`
      INSERT INTO tokens (token_hash, kind, family_id, client_id, subject, scopes, resource, expires_at, created_at)
      VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)
    `);
    const scopes = grant.scopes.join(' ');
    insert.run(hashToken(accessToken), 'access', familyId, grant.clientId, grant.subject, scopes, grant.resource,
      now + this.options.accessTtlSec * 1000, now);
    insert.run(hashToken(refreshToken), 'refresh', familyId, grant.clientId, grant.subject, scopes, grant.resource,
      now + this.options.refreshTtlSec * 1000, now);
    return { accessToken, refreshToken, expiresInSec: this.options.accessTtlSec, scopes: grant.scopes };
  }

  /** refresh token を 1 回限りで交換する。再使用を検知したら系列ごと失効させる。 */
  rotateRefreshToken(refreshToken: string, clientId: string): RefreshResult {
    const hash = hashToken(refreshToken);
    const rotate = this.db.transaction((): RefreshResult => {
      const row = this.db.prepare(`SELECT * FROM tokens WHERE token_hash = ? AND kind = 'refresh'`).get(hash) as
        TokenRow | undefined;
      if (!row) return { ok: false, reason: 'unknown' };
      if (row.client_id !== clientId) return { ok: false, reason: 'client_mismatch' };
      if (row.revoked_at != null) return { ok: false, reason: 'revoked' };
      if (row.used_at != null) {
        this.revokeFamily(row.family_id);
        return { ok: false, reason: 'reused' };
      }
      if (row.expires_at < this.now()) return { ok: false, reason: 'expired' };
      this.db.prepare(`UPDATE tokens SET used_at = ? WHERE token_hash = ?`).run(this.now(), hash);
      // 旧 access token は rotation 時点で失効させる (同時に有効な access を 1 本に保つ)。
      this.db.prepare(`UPDATE tokens SET revoked_at = ? WHERE family_id = ? AND kind = 'access' AND revoked_at IS NULL`)
        .run(this.now(), row.family_id);
      return {
        ok: true,
        tokens: this.issueInFamily(row.family_id, {
          clientId: row.client_id,
          scopes: row.scopes.split(' ').filter(Boolean),
          subject: row.subject,
          resource: row.resource,
        }),
      };
    });
    return rotate();
  }

  /** access token を検証する。無効なら null。 */
  verifyAccessToken(accessToken: string): AccessTokenInfo | null {
    if (!accessToken.startsWith(ACCESS_TOKEN_PREFIX)) return null;
    const row = this.db.prepare(`SELECT * FROM tokens WHERE token_hash = ? AND kind = 'access'`)
      .get(hashToken(accessToken)) as TokenRow | undefined;
    if (!row || row.revoked_at != null || row.expires_at < this.now()) return null;
    return {
      subject: row.subject,
      scopes: row.scopes.split(' ').filter(Boolean),
      resource: row.resource,
      familyId: row.family_id,
      clientId: row.client_id,
    };
  }

  /** RFC 7009: 渡された token (access / refresh) の系列を失効させる。未知の token は何もしない。 */
  revokeToken(token: string, clientId: string): void {
    const row = this.db.prepare(`SELECT family_id, client_id FROM tokens WHERE token_hash = ?`)
      .get(hashToken(token)) as { family_id: string; client_id: string } | undefined;
    if (row && row.client_id === clientId) this.revokeFamily(row.family_id);
  }

  revokeFamily(familyId: string): void {
    this.db.prepare(`UPDATE tokens SET revoked_at = ? WHERE family_id = ? AND revoked_at IS NULL`)
      .run(this.now(), familyId);
  }

  /** すべての token を失効させる (CLI の revoke-all)。失効させた件数を返す。 */
  revokeAll(): number {
    return this.db.prepare(`UPDATE tokens SET revoked_at = ? WHERE revoked_at IS NULL`).run(this.now()).changes;
  }

  /** 期限切れの行を掃除する。 */
  purgeExpired(): void {
    const cutoff = this.now();
    this.db.prepare(`DELETE FROM auth_codes WHERE expires_at < ?`).run(cutoff);
    this.db.prepare(`DELETE FROM tokens WHERE expires_at < ?`).run(cutoff);
  }

  countActive(): { access: number; refresh: number } {
    const rows = this.db.prepare(`
      SELECT kind, COUNT(*) AS n FROM tokens WHERE revoked_at IS NULL AND expires_at >= ? GROUP BY kind
    `).all(this.now()) as Array<{ kind: 'access' | 'refresh'; n: number }>;
    return {
      access: rows.find((row) => row.kind === 'access')?.n ?? 0,
      refresh: rows.find((row) => row.kind === 'refresh')?.n ?? 0,
    };
  }

  // ── 停止スイッチ ───────────────────────────────────────────

  isDisabled(): boolean {
    const row = this.db.prepare(`SELECT value FROM settings WHERE key = 'disabled'`).get() as { value: string } | undefined;
    return row?.value === '1';
  }

  setDisabled(disabled: boolean): void {
    this.db.prepare(`INSERT INTO settings (key, value) VALUES ('disabled', ?)
      ON CONFLICT(key) DO UPDATE SET value = excluded.value`).run(disabled ? '1' : '0');
  }
}
