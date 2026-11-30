import type { VaultVisibility } from '../vault-store.js';

export default {
  post: (allowed: boolean, existing: VaultVisibility | undefined, visibility: VaultVisibility) =>
    allowed === !(existing !== undefined && existing !== visibility),
};
