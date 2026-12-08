// Runs launchWithSecretFiles in service mode as its own process, the way a
// managed service would. Prints the child's pid once ready.
// Usage: node --import tsx run-launch.ts <secretDir> <port>   (secret from env TEST_LAUNCH_PASSWORD)
import { dirname, join } from 'node:path';
import { fileURLToPath } from 'node:url';
import { launchWithSecretFiles } from '../launch.js';
import { tcpReady } from '../readiness.js';

const [secretDir, portText] = process.argv.slice(2);
const port = Number(portText);
const fakeServer = join(dirname(fileURLToPath(import.meta.url)), 'fake-server.mjs');

const launched = await launchWithSecretFiles({
  name: 'launch-e2e',
  secretEnv: ['TEST_LAUNCH_PASSWORD'],
  files: [{ key: 'config', extension: '.conf', render: (secrets) => `password=${secrets.TEST_LAUNCH_PASSWORD}\n` }],
  command: process.execPath,
  args: (paths) => [fakeServer, '--config', paths.config!, '--port', String(port), '--secret-env', 'TEST_LAUNCH_PASSWORD'],
  ready: tcpReady({ port }),
  readyTimeoutMs: 15_000,
  secretDir,
});
console.log(`child pid ${launched.child.pid}`);
const { code } = await launched.exited;
process.exitCode = code ?? 0;
