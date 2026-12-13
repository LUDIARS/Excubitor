/**
 * Read-only dumps of what the Node Excubitor computes, taken on a real PC as the "expected"
 * answers for the C++ port (spec/plan/native-migration.md, stage 0). Nothing here writes to
 * Excubitor's data, starts or stops a service, or reaches another site.
 *
 *   node node_modules/tsx/dist/cli.mjs scripts/native/dump.ts <kind...> [--out <dir>] [--url <base>]
 *     kinds: catalog  the catalog as loadCatalog() returns it (zod output: schema order, defaults)
 *            env      each service's child environment: names, value sha256 (values never written)
 *            ipc      local-control `status` for Excubitor and every catalog service
 *            http     GET /health and the main read-only API responses
 *            all      every kind above
 *
 * Run it from the Excubitor checkout whose data you want (cwd decides ARS_ROOT and
 * excubitor.config.yaml, as for the service). --out defaults to data/native-dumps/<time>/;
 * data/ is git-ignored because the dumps describe this machine.
 */
import { createHash } from 'node:crypto';
import { existsSync, mkdirSync, writeFileSync } from 'node:fs';
import { join, resolve } from 'node:path';
import { parseArgs } from 'node:util';

import { fragmentFiles } from '../../src/catalog/fragments.js';
import { loadCatalog, type Catalog } from '../../src/catalog/loader.js';
import { requestLocalControl } from '../../src/local-control/client.js';
import { resolveInjectEnv, setGlobalEnv } from '../../src/process/inject.js';
import { setCatalogServices } from '../../src/process/service-registry.js';
import { setTopologyFromCatalog } from '../../src/process/topology.js';
import { sharedVault } from '../../src/vault/vault.js';
import { vaultDir } from '../../src/vault/vault-store.js';

const KINDS = ['catalog', 'env', 'ipc', 'http'] as const;
type Kind = (typeof KINDS)[number];

const { values, positionals } = parseArgs({
  allowPositionals: true,
  options: {
    out: { type: 'string' },
    url: { type: 'string', default: 'http://127.0.0.1:17332' },
  },
});
const unknown = positionals.filter((p) => p !== 'all' && !(KINDS as readonly string[]).includes(p));
const requested: Kind[] = positionals.includes('all') ? [...KINDS] : (positionals as Kind[]);
if (requested.length === 0 || unknown.length > 0) {
  process.stderr.write(`usage: dump.ts <${[...KINDS, 'all'].join('|')}...> [--out <dir>] [--url <base>]\n`);
  process.exit(2);
}
const outDir = resolve(values.out ?? join('data', 'native-dumps', new Date().toISOString().replace(/[:.]/g, '-')));
mkdirSync(outDir, { recursive: true });

function write(name: string, value: unknown): void {
  writeFileSync(join(outDir, name), `${JSON.stringify(value, null, 2)}\n`, 'utf8');
  process.stdout.write(`wrote ${join(outDir, name)}\n`);
}

const sha256 = (text: string): string => createHash('sha256').update(text, 'utf8').digest('hex');

let catalogCache: Catalog | null = null;
function catalog(): Catalog {
  if (!catalogCache) {
    catalogCache = loadCatalog(join(process.cwd(), 'excubitor.config.yaml'));
    // The supervisor's in-memory registrations (no DB sync).
    setTopologyFromCatalog(catalogCache);
    setCatalogServices(catalogCache.services);
    setGlobalEnv(catalogCache.global?.env ?? {});
  }
  return catalogCache;
}

function dumpCatalog(): void {
  const loaded = catalog();
  write('catalog.json', {
    fragment_files: fragmentFiles(),
    catalog: loaded,
  });
}

/** Decrypting would create keys if they were missing, and a site would fetch from its source peer. */
function envDumpBlocker(): string | null {
  const dir = vaultDir();
  const keyFile = process.platform === 'win32' ? 'vault.key.dpapi' : 'vault.key';
  const masterFile = process.platform === 'win32' ? 'master.key.dpapi' : 'master.key';
  for (const file of ['vault.json', keyFile, masterFile]) {
    if (!existsSync(join(dir, file))) return `${join(dir, file)} is missing (a dump must not create keys)`;
  }
  if (sharedVault().sourcePeerId()) return 'this site reads its Vault from a source peer (a dump must not fetch or cache)';
  return null;
}

async function dumpEnv(): Promise<void> {
  const blocker = envDumpBlocker();
  if (blocker) {
    write('env.json', { skipped: blocker });
    return;
  }
  const services: Record<string, unknown> = {};
  for (const service of catalog().services) {
    try {
      const env = await resolveInjectEnv(service);
      services[service.code] = {
        ok: true,
        names: Object.keys(env),
        sha256: Object.fromEntries(Object.entries(env).map(([name, value]) => [name, sha256(value)])),
      };
    } catch (error) {
      services[service.code] = { ok: false, error: error instanceof Error ? error.message : String(error) };
    }
  }
  write('env.json', { services });
}

async function dumpIpc(): Promise<void> {
  const ask = async (target: { kind: 'excubitor' } | { kind: 'service'; code: string }) => {
    try {
      return await requestLocalControl({ target, action: 'status', actor: 'native-dump' }, { timeoutMs: 10_000 });
    } catch (error) {
      return { client_error: error instanceof Error ? error.message : String(error) };
    }
  };
  const services: Record<string, unknown> = {};
  for (const service of catalog().services) services[service.code] = await ask({ kind: 'service', code: service.code });
  write('ipc.json', { excubitor: await ask({ kind: 'excubitor' }), services });
}

async function dumpHttp(): Promise<void> {
  const base = values.url!.replace(/\/+$/, '');
  const get = async (path: string) => {
    try {
      const response = await fetch(`${base}${path}`, { signal: AbortSignal.timeout(15_000) });
      const text = await response.text();
      let body: unknown = text;
      try {
        body = JSON.parse(text);
      } catch {
        // non-JSON bodies are kept as text
      }
      return { status: response.status, content_type: response.headers.get('content-type'), body };
    } catch (error) {
      return { fetch_error: error instanceof Error ? error.message : String(error) };
    }
  };
  const paths = ['/health', '/api/v1/services', '/api/v1/topology', '/api/v1/processes/snapshot', '/api/v1/projects'];
  const responses: Record<string, unknown> = {};
  for (const path of paths) responses[path] = await get(path);
  for (const service of catalog().services) {
    const path = `/api/v1/services/${encodeURIComponent(service.code)}`;
    responses[path] = await get(path);
  }
  write('http.json', { base, responses });
}

const runners: Record<Kind, () => void | Promise<void>> = { catalog: dumpCatalog, env: dumpEnv, ipc: dumpIpc, http: dumpHttp };
for (const kind of requested) await runners[kind]();
