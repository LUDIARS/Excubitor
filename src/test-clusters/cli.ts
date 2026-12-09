/**
 * Operator CLI for the test clusters. No command asks for or prints a password.
 *
 *   npm run test-clusters -- credentials [--rotate pg-test,garnet-test]   passwords, verifier, hashes, URLs (through Excubitor)
 *   npm run test-clusters -- status                                         ports / Vault entry names (through Excubitor)
 *
 * The binaries are the pinned ones of pg-local and garnet-app:
 * `npm run local-postgres -- install` and `npm run garnet-app -- install`.
 * This process never opens vault.json.
 */
function option(argv: string[], name: string): string | undefined {
  const index = argv.indexOf(`--${name}`);
  return index >= 0 ? argv[index + 1] : undefined;
}

async function callExcubitor(method: 'GET' | 'POST', path: string, body?: unknown): Promise<unknown> {
  const port = process.env.EXCUBITOR_PORT ?? '17332';
  const response = await fetch(`http://127.0.0.1:${port}/api/v1/test-clusters${path}`, {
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
    case 'credentials': {
      const rotate = option(argv, 'rotate')?.split(',').map((name) => name.trim()).filter(Boolean);
      print(await callExcubitor('POST', '/credentials', rotate ? { rotate } : {}));
      return;
    }
    case 'status':
      print(await callExcubitor('GET', ''));
      return;
    default:
      throw new Error('usage: test-clusters credentials|status');
  }
}

main(process.argv.slice(2)).catch((error: unknown) => {
  console.error(`[test-clusters] ${error instanceof Error ? error.message : String(error)}`);
  process.exit(1);
});
