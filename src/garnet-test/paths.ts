import { homedir } from 'node:os';
import { join } from 'node:path';
import { garnetAppPaths, type GarnetAppPaths } from '../garnet-app/paths.js';

/** Site override for the test instance's own folder (tests, or a different drive). */
export const ROOT_ENV = 'EXCUBITOR_GARNET_TEST_ROOT';

/** Catalog code of the test KVS; its `port` is the only source of the port number. */
export const GARNET_TEST_CODE = 'garnet-test';

/** Topology env Excubitor injects from the catalog (`<CODE>_PORT`). */
export const PORT_ENV = 'GARNET_TEST_PORT';

/**
 * The test instance runs the pinned Garnet and .NET runtime installed for garnet-app
 * (`npm run garnet-app -- install`), with its own working folder, port and users.
 */
export function garnetTestPaths(env: NodeJS.ProcessEnv = process.env): GarnetAppPaths {
  const app = garnetAppPaths(env);
  const localAppData = env.LOCALAPPDATA ?? join(homedir(), 'AppData', 'Local');
  const root = env[ROOT_ENV] ?? join(localAppData, 'LUDIARS', 'garnet-test');
  return { ...app, root, workDir: join(root, 'work') };
}

/** Reads the catalog port Excubitor passes as GARNET_TEST_PORT. */
export function portFromEnv(env: NodeJS.ProcessEnv = process.env): number {
  const port = Number(env[PORT_ENV]);
  if (!Number.isInteger(port) || port < 1 || port > 65535) throw new Error(`${PORT_ENV} is not set; start this from Excubitor (catalog ${GARNET_TEST_CODE})`);
  return port;
}
