/**
 * Operator CLI for the app KVS. No command asks for or prints a password.
 *
 *   npm run garnet-app -- install                  download (pinned), verify SHA-256, extract Garnet and the .NET runtime
 *   npm run garnet-app -- users [--rotate <user,...>]   passwords, hashes, URLs (through Excubitor)
 *   npm run garnet-app -- status                   install / port / Vault entry names (through Excubitor)
 *
 * users / status call the running Excubitor (loopback), which owns Vault:
 * this process never opens vault.json.
 */
import { ensureGarnetAppInstalled } from './install.js';
import { garnetAppPaths } from './paths.js';

function option(argv: string[], name: string): string | undefined {
  const index = argv.indexOf(`--${name}`);
  return index >= 0 ? argv[index + 1] : undefined;
}

async function callExcubitor(method: 'GET' | 'POST', path: string, body?: unknown): Promise<unknown> {
  const port = process.env.EXCUBITOR_PORT ?? '17332';
  const response = await fetch(`http://127.0.0.1:${port}/api/v1/garnet-app${path}`, {
    method,
    headers: body === undefined ? {} : { 'content-type': 'application/json' },
    body: body === undefined ? undefined : JSON.stringify(body),
  });
  const result = await response.json().catch(() => ({})) as { message?: string; error?: string };
  if (!response.ok) throw new Error(result.message ?? result.error ?? `HTTP ${response.status}`);
  return result;
}

const print = (value: unknown) => console.log(JSON.stringify(value, null, 2));

async function main(argv: string[]): Promise<void> {
  const [command] = argv;
  switch (command) {
    case 'install':
      print(await ensureGarnetAppInstalled(garnetAppPaths()));
      return;
    case 'users': {
      const rotate = option(argv, 'rotate')?.split(',').map((name) => name.trim()).filter(Boolean);
      print(await callExcubitor('POST', '/users', rotate ? { rotate } : {}));
      return;
    }
    case 'status':
      print(await callExcubitor('GET', ''));
      return;
    default:
      throw new Error('usage: garnet-app install|users|status');
  }
}

main(process.argv.slice(2)).catch((error: unknown) => {
  console.error(`[garnet-app] ${error instanceof Error ? error.message : String(error)}`);
  process.exit(1);
});
