/**
 * `/oauth/authorize` に来た人が本人かを、Cloudflare Access の JWT で確かめる。
 *
 * Access は authorize の path だけを守り (本人の email 1 件の policy)、その JWT
 * (`Cf-Access-Jwt-Assertion`) の署名・iss・aud・期限を Ex 既存の検証器で確かめたうえで、
 * email を設定の許可リストと照合する (Access 側の policy の誤りに備えた 2 重の確認)。
 *
 * @implements SPEC-EX-REMOTE-MCP-DUET
 */

import {
  accessJwtKeyId,
  createAccessKeySource,
  parseAccessJwtConfig,
  verifyAccessJwt,
  type AccessKeySource,
} from '../security/cf-access-jwt.js';
import type { RemoteMcpSection } from './config.js';

export const ACCESS_JWT_HEADER = 'cf-access-jwt-assertion';

export type IdentityResult = { ok: true; email: string } | { ok: false; reason: string };

export interface AccessIdentityVerifier {
  verify(jwt: string | undefined): Promise<IdentityResult>;
}

export function createAccessIdentityVerifier(
  config: Pick<RemoteMcpSection, 'access' | 'allowed_emails'>,
  keys?: AccessKeySource,
  now: () => number = Date.now,
): AccessIdentityVerifier {
  const jwtConfig = parseAccessJwtConfig({ teamDomain: config.access.team_domain, audience: config.access.audience });
  if (!jwtConfig) {
    throw new Error('remote_mcp.access must be a <team>.cloudflareaccess.com domain and a 64-hex audience tag');
  }
  const keySource = keys ?? createAccessKeySource(jwtConfig);
  const allowed = new Set(config.allowed_emails.map((email) => email.toLowerCase()));

  return {
    async verify(jwt: string | undefined): Promise<IdentityResult> {
      if (!jwt) return { ok: false, reason: 'access_jwt_missing' };
      const kid = accessJwtKeyId(jwt);
      if (!kid) return { ok: false, reason: 'access_jwt_malformed' };
      const result = verifyAccessJwt(jwt, jwtConfig, await keySource.key(kid), Math.floor(now() / 1000));
      if (!result.ok) return { ok: false, reason: `access_jwt_${result.reason}` };
      const email = result.subject?.toLowerCase() ?? '';
      if (!allowed.has(email)) return { ok: false, reason: 'email_not_allowed' };
      return { ok: true, email };
    },
  };
}
