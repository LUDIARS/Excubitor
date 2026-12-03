import { isDeepStrictEqual } from 'node:util';

export default {
  /** @spec SPEC-EX-VITE-SECURITY-LOCK */
  post(result, before, after, releases) {
    const vite = 'lib/lapilli/packages/log-weaver/node_modules/vite';
    if (!result || after.packages[vite]?.version !== '8.3.7') return false;
    for (const [path, release] of Object.entries(releases)) {
      const entry = after.packages[path];
      if (entry?.version !== release.version || entry.resolved !== release.dist.tarball
        || entry.integrity !== release.dist.integrity) return false;
    }
    const restored = structuredClone(after);
    for (const path of Object.keys(releases)) restored.packages[path] = before.packages[path];
    return isDeepStrictEqual(restored, before);
  },
};
