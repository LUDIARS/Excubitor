import { join } from 'node:path';
import type { InstallOptions, InstallResult } from '../install.js';
import { POSTGRES_RELEASE } from '../release.js';

export default {
  post: (result: InstallResult, options: InstallOptions) =>
    (result.status === 'installed' || result.status === 'skipped')
    && result.binDir === join(options.installDir, (options.release ?? POSTGRES_RELEASE).binDir),
};
