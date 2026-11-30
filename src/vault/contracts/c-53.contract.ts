import type { VaultVisibilityOrigin } from '../vault-visibility-origin.js';

export default {
  post: (allowed: boolean, input: VaultVisibilityOrigin) => {
    if (input.secFetchSite !== undefined && input.secFetchSite !== 'same-origin') return !allowed;
    const origin = input.origin && URL.canParse(input.origin) ? new URL(input.origin) : null;
    if (origin === null || input.origin !== origin.origin || origin.host !== input.host) return !allowed;
    return allowed === (origin.protocol === input.protocol || input.allowlist.origins.has(origin.origin));
  },
};
