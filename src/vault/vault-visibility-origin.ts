import { createMiddleware } from 'hono/factory';
import { EMPTY_BROWSER_ALLOWLIST, type BrowserAllowlist } from '../security/browser-allowlist.js';
import { contract } from '@ludiars/log-weaver'; /* augur-inject:import:95943883 */
import augurContract_089f337a from './contracts/c-53.contract.js'; /* augur-inject:contract-predicate:981e17c6 */

export const VAULT_VISIBILITY_PATH = '/api/v1/vault/entries/:name/visibility';

export interface VaultVisibilityOrigin {
  origin: string | undefined;
  secFetchSite: string | undefined;
  host: string;
  protocol: string;
  allowlist: BrowserAllowlist;
}

export function allowsVaultVisibilityOrigin(input: VaultVisibilityOrigin): boolean {
  const { origin, secFetchSite, host, protocol, allowlist } = input;
  if (!origin || (secFetchSite !== undefined && secFetchSite !== 'same-origin')) return false;
  const url = URL.parse(origin);
  if (!url || url.origin !== origin || url.host !== host) return false;
  // The management guard independently verifies the allowed host and any Access JWT.
  return url.protocol === protocol || allowlist.origins.has(origin);
}
// @ts-expect-error augur-inject
allowsVaultVisibilityOrigin = contract(allowsVaultVisibilityOrigin, { ...augurContract_089f337a, contractId: 'C-53', mode: 'observe', sample: 1, where: 'src/vault/vault-visibility-origin.ts:14', rule: 'contract-wrap', id: '089f337a' }); /* augur-inject:contract-wrap:089f337a */

export function vaultVisibilityOriginGuard(allowlist: BrowserAllowlist = EMPTY_BROWSER_ALLOWLIST) {
  return createMiddleware(async (c, next) => {
    const url = new URL(c.req.url);
    const allowed = allowsVaultVisibilityOrigin({
      origin: c.req.header('origin'),
      secFetchSite: c.req.header('sec-fetch-site'),
      host: c.req.header('host') ?? url.host,
      protocol: url.protocol,
      allowlist,
    });
    if (!allowed) return c.json({ error: 'local_origin_required' }, 403);
    await next();
  });
}
