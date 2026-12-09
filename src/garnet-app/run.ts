/**
 * Excubitor entry for catalog code garnet-app. Starts Garnet (memory only, ACL from
 * Vault through the secret launcher), then follows it and exits non-zero when it
 * stops, so Excubitor's restart policy brings it back. Excubitor stops services by
 * killing the process tree, which ends Garnet too; nothing is lost that should be kept.
 */
import { garnetAppPaths, portFromEnv } from './paths.js';
import { startGarnetApp } from './server.js';

let server: Awaited<ReturnType<typeof startGarnetApp>> | undefined;

async function main(): Promise<void> {
  const port = portFromEnv();
  server = await startGarnetApp({ paths: garnetAppPaths(), port });
  const stop = () => {
    server?.stop();
    process.exit(1);
  };
  process.once('SIGINT', stop);
  process.once('SIGTERM', stop);
  console.log(`[garnet-app] running on 127.0.0.1:${port}`);
  const { code, signal } = await server.exited;
  server = undefined;
  throw new Error(`Garnet exited (code ${code ?? 'none'}${signal ? `, signal ${signal}` : ''})`);
}

main().catch((error: unknown) => {
  // A child is not ended with its parent on Windows; never leave Garnet running without the wrapper.
  server?.stop();
  console.error(`[garnet-app] ${error instanceof Error ? error.message : String(error)}`);
  process.exit(1);
});
