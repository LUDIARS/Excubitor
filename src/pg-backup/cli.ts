/**
 * Operator CLI for the backups of pg-local. No command asks for or prints a password or key.
 *
 *   npm run pg-backup -- key [--rotate]                   generate the encryption key into Vault, bind it to pg-backup
 *   npm run pg-backup -- status                           retention check, generations, restores, last drill
 *   npm run pg-backup -- prune                            remove generations and restored copies past their age
 *   npm run pg-backup -- drill [--generation <stamp>] [--database <db>]
 *   npm run pg-backup -- restore --database <db> [--generation <stamp>]
 *   npm run pg-backup -- step <restore-id> <step>         after running that step on the restored database
 *   npm run pg-backup -- publish <restore-id>             stop the service first
 *   npm run pg-backup -- discard <restore-id>
 *
 * Every command calls the running Excubitor (loopback), which owns Vault.
 */
import { request } from 'node:http';

function option(argv: string[], name: string): string | undefined {
  const index = argv.indexOf(`--${name}`);
  return index >= 0 ? argv[index + 1] : undefined;
}

async function callExcubitor(method: 'GET' | 'POST', path: string, body?: unknown): Promise<unknown> {
  const port = process.env.EXCUBITOR_PORT ?? '17332';
  // A restore or a drill answers when it has ended, which can take far longer than the five minutes fetch waits.
  const { status, text } = await new Promise<{ status: number; text: string }>((resolve, reject) => {
    const call = request(`http://127.0.0.1:${port}/api/v1/pg-backup${path}`, {
      method,
      headers: body === undefined ? {} : { 'content-type': 'application/json' },
    }, (response) => {
      let received = '';
      response.setEncoding('utf8');
      response.on('data', (chunk: string) => { received += chunk; });
      response.on('end', () => resolve({ status: response.statusCode ?? 0, text: received }));
      response.on('error', reject);
    });
    call.on('error', reject);
    call.end(body === undefined ? undefined : JSON.stringify(body));
  });
  let result: { message?: string; error?: string } = {};
  try {
    result = JSON.parse(text) as typeof result;
  } catch {
    // No JSON: the status says enough.
  }
  if (status < 200 || status > 299) throw new Error(result.message ?? result.error ?? `HTTP ${status}`);
  return result;
}

const print = (value: unknown) => console.log(JSON.stringify(value, null, 2));

function defined(values: Record<string, string | undefined>): Record<string, string> {
  return Object.fromEntries(Object.entries(values).filter(([, value]) => value !== undefined)) as Record<string, string>;
}

async function main(argv: string[]): Promise<void> {
  const [command, id, step] = argv;
  switch (command) {
    case 'key':
      print(await callExcubitor('POST', '/key', { rotate: argv.includes('--rotate') }));
      return;
    case 'status':
      print(await callExcubitor('GET', ''));
      return;
    case 'prune':
      print(await callExcubitor('POST', '/prune', {}));
      return;
    case 'drill':
      print(await callExcubitor('POST', '/drill', defined({ generation: option(argv, 'generation'), database: option(argv, 'database') })));
      return;
    case 'restore':
      print(await callExcubitor('POST', '/restore', defined({ database: option(argv, 'database'), generation: option(argv, 'generation') })));
      return;
    case 'step':
      if (!id || !step) throw new Error('usage: step <restore-id> <step>');
      print(await callExcubitor('POST', `/restore/${encodeURIComponent(id)}/step`, { step }));
      return;
    case 'publish':
    case 'discard':
      if (!id) throw new Error(`usage: ${command} <restore-id>`);
      print(await callExcubitor('POST', `/restore/${encodeURIComponent(id)}/${command}`, {}));
      return;
    default:
      throw new Error('usage: pg-backup key|status|prune|drill|restore|step|publish|discard');
  }
}

main(process.argv.slice(2)).catch((error: unknown) => {
  console.error(`[pg-backup] ${error instanceof Error ? error.message : String(error)}`);
  process.exit(1);
});
