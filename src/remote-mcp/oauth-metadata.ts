/**
 * OAuth のメタデータ文書 (RFC 9728 Protected Resource Metadata / RFC 8414 AS Metadata) と、
 * 401 に付ける WWW-Authenticate を組み立てる。
 *
 * claude.ai は 401 の `WWW-Authenticate: Bearer resource_metadata="..."` から PRM を引き、
 * `authorization_servers` の先頭だけを使う。PRM の `resource` は MCP の URL と完全一致させる。
 *
 * @implements SPEC-EX-REMOTE-MCP-DUET
 */

import { resourceUrl, type RemoteMcpSection } from './config.js';
import { ALL_SCOPES } from './scopes.js';

type BaseConfig = Pick<RemoteMcpSection, 'public_base_url'>;

export const PRM_PATH = '/.well-known/oauth-protected-resource';
export const AS_METADATA_PATH = '/.well-known/oauth-authorization-server';
export const AUTHORIZE_PATH = '/oauth/authorize';
export const TOKEN_PATH = '/oauth/token';
export const REVOKE_PATH = '/oauth/revoke';

/** PRM は path 付き (RFC 9728 §3.1、`/mcp` を挿入した形) を正とし、path 無しも同じ内容で返す。 */
export function protectedResourceMetadataUrl(config: BaseConfig): string {
  return `${config.public_base_url}${PRM_PATH}/mcp`;
}

export function protectedResourceMetadata(config: BaseConfig): Record<string, unknown> {
  return {
    resource: resourceUrl(config),
    authorization_servers: [config.public_base_url],
    scopes_supported: ALL_SCOPES,
    bearer_methods_supported: ['header'],
    resource_name: 'Excubitor (LUDIARS service supervisor)',
  };
}

export function authorizationServerMetadata(config: BaseConfig): Record<string, unknown> {
  const base = config.public_base_url;
  return {
    issuer: base,
    authorization_endpoint: `${base}${AUTHORIZE_PATH}`,
    token_endpoint: `${base}${TOKEN_PATH}`,
    revocation_endpoint: `${base}${REVOKE_PATH}`,
    response_types_supported: ['code'],
    grant_types_supported: ['authorization_code', 'refresh_token'],
    code_challenge_methods_supported: ['S256'],
    token_endpoint_auth_methods_supported: ['client_secret_basic', 'client_secret_post'],
    revocation_endpoint_auth_methods_supported: ['client_secret_basic', 'client_secret_post'],
    scopes_supported: ALL_SCOPES,
    // 事前登録の 1 件だけを受ける。DCR / CIMD は意図して出さない。
    client_id_metadata_document_supported: false,
  };
}

export function wwwAuthenticate(config: BaseConfig, error?: 'invalid_token'): string {
  const parts = [`resource_metadata="${protectedResourceMetadataUrl(config)}"`];
  if (error) parts.push(`error="${error}"`);
  return `Bearer ${parts.join(', ')}`;
}
