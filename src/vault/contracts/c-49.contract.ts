import type { VaultEntryView } from '../vault-entry-view.js';

export default {
  post: (result: VaultEntryView, _name: string, entry: { secret?: boolean }, _usedBy: string[], plainValue?: string) =>
    entry.secret === false
      ? result.secret === false && result.value === plainValue
      : result.secret === true && !('value' in result),
};
