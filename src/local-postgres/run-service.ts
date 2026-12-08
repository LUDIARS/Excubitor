/**
 * Excubitor entry for catalog code pg-local. Starts the Postgres Windows service
 * (which runs under its own non-administrator account), waits until the catalog
 * port accepts connections, then follows the service and exits non-zero when it
 * stops, so Excubitor's restart policy brings it back.
 *
 * Stopping this process does not stop the database: Excubitor ends processes with
 * a forced kill, which would be a crash for Postgres. Stop the DB with
 * `npm run local-postgres -- service stop` (a clean shutdown).
 */
import { tcpReady } from '../secret-launcher/readiness.js';
import { queryService, startService } from './windows-service.js';

const READY_TIMEOUT_MS = 120_000;
const FOLLOW_INTERVAL_MS = 15_000;
const sleep = (ms: number) => new Promise((done) => setTimeout(done, ms));

/** Port from the topology env Excubitor injects from the catalog (`PG_LOCAL_PORT`). */
export function portFromEnv(env: NodeJS.ProcessEnv = process.env): number {
  const port = Number(env.PG_LOCAL_PORT);
  if (!Number.isInteger(port) || port < 1 || port > 65535) throw new Error('PG_LOCAL_PORT is not set; start this from Excubitor (catalog pg-local)');
  return port;
}

async function waitRunning(port: number): Promise<void> {
  const controller = new AbortController();
  const timer = setTimeout(() => controller.abort(), READY_TIMEOUT_MS);
  try {
    while (!controller.signal.aborted && await queryService() !== 'running') await sleep(500);
    await tcpReady({ port })({ signal: controller.signal });
    if (controller.signal.aborted) throw new Error(`not accepting connections within ${READY_TIMEOUT_MS} ms`);
  } finally {
    clearTimeout(timer);
  }
}

async function main(): Promise<void> {
  const port = portFromEnv();
  const state = await queryService();
  if (state === 'missing') throw new Error('the Windows service is not registered; run the provision step (spec/feature/local-postgres.md)');
  if (state !== 'running') await startService();
  await waitRunning(port);
  console.log(`[pg-local] running on 127.0.0.1:${port}`);
  for (;;) {
    await sleep(FOLLOW_INTERVAL_MS);
    const now = await queryService();
    if (now !== 'running') throw new Error(`service is ${now}`);
  }
}

main().catch((error: unknown) => {
  console.error(`[pg-local] ${error instanceof Error ? error.message : String(error)}`);
  process.exit(1);
});
