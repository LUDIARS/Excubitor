import type { VaultVisibility } from '../vault-store.js';

export default {
  post: (result: VaultVisibility, entry: { visibility?: VaultVisibility }) =>
    result === (entry.visibility === 'shared' ? 'shared' : 'secret'),
};
