import type { GarnetAppInstallResult } from '../install.js';
import type { GarnetAppPaths } from '../paths.js';

const STATUSES = new Set(['installed', 'skipped']);

export default {
  post: (result: GarnetAppInstallResult, paths: GarnetAppPaths) =>
    STATUSES.has(result.garnet) && STATUSES.has(result.runtime)
    && result.executable === paths.executable && result.runtimeDir === paths.runtimeDir,
};
