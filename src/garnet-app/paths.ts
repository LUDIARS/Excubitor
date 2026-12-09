import { homedir } from 'node:os';
import { join } from 'node:path';
import { DOTNET_RUNTIME_RELEASE, GARNET_EXECUTABLE, GARNET_RELEASE, type PinnedArchive } from './release.js';

/** Site override for the folder that holds the binaries and the working folder (tests, or a different drive). */
export const ROOT_ENV = 'EXCUBITOR_GARNET_APP_ROOT';

/** Catalog code of the app KVS; its `port` is the only source of the port number. */
export const GARNET_APP_CODE = 'garnet-app';

/** Topology env Excubitor injects from the catalog (`<CODE>_PORT`). */
export const PORT_ENV = 'GARNET_APP_PORT';

export interface GarnetAppPaths {
  /** `%LOCALAPPDATA%\LUDIARS\garnet-app`: per OS user, outside every repository. */
  root: string;
  /** `<root>\bin\garnet-<version>`. */
  garnetDir: string;
  /** `<garnetDir>\net10.0\GarnetServer.exe`. */
  executable: string;
  /** `<root>\bin\dotnet-runtime-<version>`, handed to Garnet as DOTNET_ROOT. */
  runtimeDir: string;
  /**
   * `<root>\work`: Garnet's working folder and its log / checkpoint folder. Nothing is
   * persisted, so it stays empty; a file here means persistence was switched on.
   */
  workDir: string;
}

export function garnetAppPaths(
  env: NodeJS.ProcessEnv = process.env,
  garnet: PinnedArchive = GARNET_RELEASE,
  runtime: PinnedArchive = DOTNET_RUNTIME_RELEASE,
): GarnetAppPaths {
  const localAppData = env.LOCALAPPDATA ?? join(homedir(), 'AppData', 'Local');
  const root = env[ROOT_ENV] ?? join(localAppData, 'LUDIARS', 'garnet-app');
  const garnetDir = join(root, 'bin', garnet.id);
  return {
    root,
    garnetDir,
    executable: join(garnetDir, GARNET_EXECUTABLE),
    runtimeDir: join(root, 'bin', runtime.id),
    workDir: join(root, 'work'),
  };
}

/** Reads the catalog port Excubitor passes as GARNET_APP_PORT. */
export function portFromEnv(env: NodeJS.ProcessEnv = process.env): number {
  const port = Number(env[PORT_ENV]);
  if (!Number.isInteger(port) || port < 1 || port > 65535) throw new Error(`${PORT_ENV} is not set; start this from Excubitor (catalog ${GARNET_APP_CODE})`);
  return port;
}
