/**
 * Excubitor entry for catalog code garnet-test: the same memory-only Garnet as
 * garnet-app (src/garnet-app/server.ts), with its own working folder, port and the
 * test user. Exits non-zero when Garnet stops, so the restart policy brings it back.
 */
import { startGarnet } from '../garnet-app/server.js';
import { garnetTestPaths, portFromEnv } from './paths.js';
import { TEST_INSTANCE } from './users.js';

let server: Awaited<ReturnType<typeof startGarnet>> | undefined;

async function main(): Promise<void> {
  const port = portFromEnv();
  server = await startGarnet({ paths: garnetTestPaths(), port }, TEST_INSTANCE);
  const stop = () => {
    server?.stop();
    process.exit(1);
  };
  process.once('SIGINT', stop);
  process.once('SIGTERM', stop);
  console.log(`[garnet-test] running on 127.0.0.1:${port}`);
  const { code, signal } = await server.exited;
  server = undefined;
  throw new Error(`Garnet exited (code ${code ?? 'none'}${signal ? `, signal ${signal}` : ''})`);
}

main().catch((error: unknown) => {
  server?.stop();
  console.error(`[garnet-test] ${error instanceof Error ? error.message : String(error)}`);
  process.exit(1);
});
