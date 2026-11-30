import type { VaultVisibility } from '../vault-store.js';

type Entry = {
  visibility?: VaultVisibility;
  secret?: unknown;
  sealed: { iv: string; tag: string; ct: string };
  updated_at: number;
};

export default {
  post: (result: Entry, entry: Entry) =>
    result.visibility === (entry.visibility ?? (entry.secret === false ? 'shared' : 'secret')) &&
    !Object.hasOwn(result, 'secret') &&
    result.updated_at === entry.updated_at &&
    result.sealed === entry.sealed,
};
