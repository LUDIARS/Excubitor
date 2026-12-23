/**
 * What excubitor-backend.exe (native) already does itself. The exe passes the list to this Node
 * backend as EXCUBITOR_NATIVE_OWNS (comma separated, native/src/backend/native_owned.hpp) and Node
 * skips each named part, so the two never run the same loop. Without the exe the variable is unset
 * and Node does everything, as before.
 *   retention      the liveness_history sweep (段5a-1)
 *   catalog-watch  the catalog file watch; the exe calls /api/v1/internal/native/catalog-reload (段5a-2)
 *   monitor        the process list, the health and inventory rounds and their Discord messages (段5b); the exe
 *                  sends the results to /api/v1/internal/native/process-snapshot and .../health
 *   updates        the update state of every checkout and the scan for new repositories (段5c): the exe answers
 *                  /api/v1/updates and /api/v1/discovery, so Node does not run git for them
 *   logs           the log tails, the error rules, the daily Parquet packing and the log routes (段5d)
 *   memory         the memory and CPU samples, their error tasks and this machine's alerts (段5e); the exe sends
 *                  the alerts to /api/v1/internal/native/resource-alerts
 *   federation     the other nodes (段5g): the peers' health, the overview, the listener for them, and the operations,
 *                  bundles and builds they and this node ask for. What Node still answers there (Colab) arrives with
 *                  the caller the exe checked (x-excubitor-native-caller, federation/native-caller.ts)
 *   guards         what guards this machine (段5h): the traffic watch, the blocks, the DNS filter, the Cloudflare
 *                  broker, the public entrance with its record and daily report, the security reports. The exe
 *                  answers their routes, so Node neither starts nor mounts them
 *   viewer         data/viewer-manifest.json, what the viewer worker may show (段5i)
 *   mcp            /mcp and the entry in <arsRoot>/.mcp.json (段6a)
 *   auto-fix       the crashes of Anatomia handed to Concordia (段6c); the runs of Claude Code start only from routes
 *   aws-compute    the computing jobs on AWS, their loop and their routes (段6d)
 */
import { timingSafeEqual } from 'node:crypto';

export type NativeOwnedPart = 'retention' | 'catalog-watch' | 'monitor' | 'updates' | 'logs' | 'memory' | 'federation' | 'guards' | 'viewer' | 'mcp' | 'auto-fix' | 'aws-compute';

export function nativeOwns(part: NativeOwnedPart, env: NodeJS.ProcessEnv = process.env): boolean {
  const raw = env.EXCUBITOR_NATIVE_OWNS;
  if (!raw) return false;
  return raw.split(',').map((item) => item.trim()).includes(part);
}

/**
 * The exe's calls on the internal port carry this boot's EXCUBITOR_NATIVE_TOKEN. Without the
 * variable nothing matches.
 */
export function nativeTokenMatches(given: string | undefined, env: NodeJS.ProcessEnv = process.env): boolean {
  const expected = env.EXCUBITOR_NATIVE_TOKEN;
  if (!expected || !given) return false;
  const a = Buffer.from(given);
  const b = Buffer.from(expected);
  return a.length === b.length && timingSafeEqual(a, b);
}
