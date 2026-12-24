/**
 * Operator CLI for the local control DB. No command asks for or prints a password.
 *
 *   npm run local-postgres -- install                 download (pinned), verify SHA-256, extract
 *   npm run local-postgres -- initialize              initdb + settings (through Excubitor; password generated into Vault)
 *   npm run local-postgres -- provision [--dry-run] [--worker-sid <SID>]   admin step: service account, ACLs, service rights
 *   npm run local-postgres -- roles [--rotate <role,...>]   roles, databases, passwords, URLs (through Excubitor)
 *   npm run local-postgres -- status                  install / cluster / Vault entry names (through Excubitor)
 *   npm run local-postgres -- service start|stop|status
 *
 * initialize / roles / status call the running Excubitor (loopback), which owns Vault:
 * this process never opens vault.json.
 */
import { ensurePostgresInstalled } from './install.js';
import { pgLocalPaths } from './paths.js';
import { provision, provisionPlan } from './provision.js';
import { queryService, startService, stopService } from './windows-service.js';

function option(argv: string[], name: string): string | undefined {
  const index = argv.indexOf(`--${name}`);
  return index >= 0 ? argv[index + 1] : undefined;
}

async function callExcubitor(method: 'GET' | 'POST', path: string, body?: unknown): Promise<unknown> {
  const port = process.env.EXCUBITOR_PORT ?? '17332';
  const response = await fetch(`http://127.0.0.1:${port}/api/v1/local-postgres${path}`, {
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
  const [command, sub] = argv;
  switch (command) {
    case 'install':
      print(await ensurePostgresInstalled({ installDir: pgLocalPaths().installDir }));
      return;
    case 'initialize':
      print(await callExcubitor('POST', '/initialize', {}));
      return;
    case 'roles': {
      const rotate = option(argv, 'rotate')?.split(',').map((name) => name.trim()).filter(Boolean);
      print(await callExcubitor('POST', '/roles', rotate ? { rotate } : {}));
      return;
    }
    case 'status':
      print(await callExcubitor('GET', ''));
      return;
    case 'provision': {
      const steps = await provisionPlan(option(argv, 'worker-sid'));
      if (argv.includes('--dry-run')) {
        for (const step of steps) console.log(`- ${step.label}\n    ${step.command} ${step.args.join(' ')}`);
        return;
      }
      await provision(steps, (line) => console.log(`[pg-local] ${line}`));
      console.log('[pg-local] provisioned; start it from Excubitor (pg-local)');
      return;
    }
    case 'service':
      if (sub === 'start') await startService();
      else if (sub === 'stop') await stopService();
      else if (sub !== 'status') throw new Error('usage: service start|stop|status');
      console.log(`[pg-local] ${await queryService()}`);
      return;
    default:
      throw new Error('usage: local-postgres install|initialize|provision|roles|status|service');
  }
}

main(process.argv.slice(2)).catch((error: unknown) => {
  console.error(`[pg-local] ${error instanceof Error ? error.message : String(error)}`);
  process.exit(1);
});
