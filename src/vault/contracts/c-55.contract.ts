import type { VaultVisibility } from '../vault-store.js';

export default {
  post: (result: Record<string, VaultVisibility>, names: readonly string[], visibility: Record<string, VaultVisibility>) =>
    Object.keys(result).length === new Set(names).size && names.every(name =>
      Object.hasOwn(result, name) && result[name] === (Object.hasOwn(visibility, name) ? (visibility[name] ?? 'secret') : 'secret')),
};
