/**
 * token / revoke endpoint の client 認証 (client_secret_basic / client_secret_post)。
 * 受けるのは事前登録の 1 件だけ。
 *
 * @implements SPEC-EX-REMOTE-MCP-DUET
 */

import { constantTimeEqual } from './secrets.js';

export interface RegisteredClient {
  clientId: string;
  clientSecret: string;
}

export type ClientAuthResult = { ok: true; clientId: string } | { ok: false };

function parseBasic(header: string | undefined): { id: string; secret: string } | null {
  if (!header?.toLowerCase().startsWith('basic ')) return null;
  let decoded: string;
  try {
    decoded = Buffer.from(header.slice(6).trim(), 'base64').toString('utf8');
  } catch {
    return null;
  }
  const colon = decoded.indexOf(':');
  if (colon < 0) return null;
  // RFC 6749 §2.3.1: client_id / secret は form-urlencoded された上で Basic に入る。
  try {
    return {
      id: decodeURIComponent(decoded.slice(0, colon).replace(/\+/g, ' ')),
      secret: decodeURIComponent(decoded.slice(colon + 1).replace(/\+/g, ' ')),
    };
  } catch {
    return null;
  }
}

export function authenticateClient(
  registered: RegisteredClient,
  authorizationHeader: string | undefined,
  form: URLSearchParams,
): ClientAuthResult {
  const basic = parseBasic(authorizationHeader);
  const id = basic?.id ?? form.get('client_id') ?? '';
  const secret = basic?.secret ?? form.get('client_secret') ?? '';
  if (!id || !secret) return { ok: false };
  const ok = constantTimeEqual(id, registered.clientId) && constantTimeEqual(secret, registered.clientSecret);
  return ok ? { ok: true, clientId: registered.clientId } : { ok: false };
}
