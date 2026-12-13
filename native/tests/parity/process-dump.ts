/**
 * The Node side of process-parity.mjs: what listListeners(), readProcessIdentity() and
 * reconcile.ts describeProcess return on this machine, as JSON on stdout. Reads only; starts
 * nothing but the OS listing commands.
 *   node node_modules/tsx/dist/cli.mjs native/tests/parity/process-dump.ts listeners
 *   node node_modules/tsx/dist/cli.mjs native/tests/parity/process-dump.ts identity <pid...>
 *   node node_modules/tsx/dist/cli.mjs native/tests/parity/process-dump.ts describe <pid...>
 */
import { readProcessIdentity } from '../../../src/process/identity.js';
import { listProcesses } from '../../../src/memory/process-sampler.js';
import { listListeners } from '../../../src/scanner/ports.js';

const [kind, ...rest] = process.argv.slice(2);
if (kind === 'listeners') {
  process.stdout.write(`${JSON.stringify(await listListeners(), null, 2)}\n`);
} else if (kind === 'identity') {
  // The Windows start-time batcher's timer is unref'd; keep the loop alive until it answers.
  const keepAlive = setInterval(() => {}, 1000);
  const out: Record<string, number | null> = {};
  const identities = await Promise.all(rest.map((text) => readProcessIdentity(Number(text))));
  clearInterval(keepAlive);
  rest.forEach((text, index) => {
    const identity = identities[index];
    out[text] = identity ? identity.startedAt.getTime() : null;
  });
  process.stdout.write(`${JSON.stringify(out, null, 2)}\n`);
} else if (kind === 'describe') {
  // reconcile.ts describeProcess without a snapshot: one listProcesses() for every pid.
  const processes = await listProcesses();
  const out: Record<string, { name: string; commandLine: string } | null> = {};
  for (const text of rest) {
    const entry = processes?.find((p) => p.pid === Number(text));
    out[text] = entry ? { name: entry.name ?? '', commandLine: entry.commandLine ?? '' } : null;
  }
  process.stdout.write(`${JSON.stringify(out, null, 2)}\n`);
} else {
  process.stderr.write('usage: process-dump.ts listeners | identity <pid...> | describe <pid...>\n');
  process.exit(2);
}
