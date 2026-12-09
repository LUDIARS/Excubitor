/**
 * Excubitor entry for catalog code pg-test. Builds the test cluster from nothing on
 * every start (see server.ts), then follows postgres and exits non-zero when it stops,
 * so Excubitor's restart policy brings it back. Excubitor ends the process tree with a
 * forced kill; that loses nothing, because the next start throws the data away anyway.
 */
import { pgTestPaths, portFromEnv } from './paths.js';
import { startPgTest, type PgTestServer } from './server.js';

let server: PgTestServer | undefined;

async function main(): Promise<void> {
  const port = portFromEnv();
  server = await startPgTest({ paths: pgTestPaths(), port });
  const stop = () => {
    void (server?.stop() ?? Promise.resolve()).finally(() => process.exit(1));
  };
  process.once('SIGINT', stop);
  process.once('SIGTERM', stop);
  console.log(`[pg-test] running on 127.0.0.1:${port}`);
  const { code, signal } = await server.exited;
  server = undefined;
  throw new Error(`postgres exited (code ${code ?? 'none'}${signal ? `, signal ${signal}` : ''})`);
}

main().catch(async (error: unknown) => {
  // A child is not ended with its parent on Windows; never leave postgres running without the wrapper.
  await server?.stop().catch(() => {});
  console.error(`[pg-test] ${error instanceof Error ? error.message : String(error)}`);
  process.exit(1);
});
