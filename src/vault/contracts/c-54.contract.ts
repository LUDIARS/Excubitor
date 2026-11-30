import type { VaultDoc } from '../vault-store.js';

type Entries = VaultDoc['entries'];

export default {
  post: (result: Array<[string, Entries[string]]>, entries: Entries, name?: string) => {
    const expected = Object.keys(entries).filter(key => entries[key]?.visibility === 'shared' && (name === undefined || key === name));
    return result.length === expected.length && result.every(([key, entry]) => expected.includes(key) && entries[key] === entry);
  },
};
