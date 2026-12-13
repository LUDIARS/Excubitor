/**
 * Writes the encrypted-file fixtures the C++ port decrypts in its tests (stage 2), produced by the
 * Node code itself so the formats cannot drift:
 *   config.enc    encryptJson() — scrypt(N=16384, r=8, p=1) + AES-256-GCM, {v,salt,iv,tag,data}
 *   vault.json    sealValue() per entry — AES-256-GCM with the variable name as AAD (a project
 *                 entry uses JSON ["project", <id>, <name>]); read back through the Vault class
 *   expected.json the test-only secrets and every plaintext the C++ side must recover, plus
 *                 serviceAgentToken() (exsa1.<code>.<HMAC>) for a few codes
 * The keys are fixed test values, never a machine's keys. DPAPI wrapping is not covered here: it
 * is per user, so stage 2 checks it on the PC against the live files.
 *
 *   node node_modules/tsx/dist/cli.mjs scripts/native/make-crypto-fixtures.ts [--out native/tests/fixtures/crypto]
 */
import { mkdtempSync, mkdirSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join, resolve } from 'node:path';
import { parseArgs } from 'node:util';

import { decryptJson, encryptJson } from '../../src/secrets/crypto.js';
import { serviceAgentToken } from '../../src/secrets/service-agent-token.js';
import { Vault } from '../../src/vault/vault.js';
import { openValue, sealValue } from '../../src/vault/vault-crypto.js';

const { values } = parseArgs({ options: { out: { type: 'string', default: 'native/tests/fixtures/crypto' } } });
const outDir = resolve(values.out!);
mkdirSync(outDir, { recursive: true });

const MASTER_SECRET = 'excubitor-native-fixture-master-secret ✓';
const DEK = Buffer.from('000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f', 'hex');
const UPDATED_AT = 1_765_584_000_000;

const config = {
  service_runtime_config: { demo: { url: 'http://127.0.0.1:4000', nested: { list: [1, 2.5, null, true] } } },
  domain_root: '.example.test',
  unicode: 'こんにちは "quoted" \\ back\nslash',
};
const configBlob = encryptJson(config, MASTER_SECRET);
if (JSON.stringify(decryptJson(configBlob, MASTER_SECRET)) !== JSON.stringify(config)) throw new Error('config round trip failed');

const sharedValues: Record<string, string> = {
  API_TOKEN: 'tok-123',
  EMPTY_VALUE: '',
  MULTI_LINE: 'line1\nline2\r\n',
  UNICODE_VALUE: '日本語 ✓ 😀',
};
const projectId = 'demo-project';
const projectValues: Record<string, string> = { PROJECT_ONLY: 'project-secret' };
const projectAad = (name: string) => JSON.stringify(['project', projectId, name]);

const entries = Object.fromEntries(Object.entries(sharedValues).map(([name, value], index) => [
  name,
  { sealed: sealValue(DEK, name, value), updated_at: UPDATED_AT, visibility: index === 0 ? 'shared' : 'secret' },
]));
const vaultDoc = {
  version: 1,
  entries,
  bindings: { demo: ['API_TOKEN', 'MULTI_LINE', 'UNICODE_VALUE'], other: ['EMPTY_VALUE', 'MISSING_NAME'] },
  overrides: {},
  source_peer_id: null,
  cache: {},
};
const projectSealed = Object.fromEntries(Object.entries(projectValues).map(([name, value]) => [
  name,
  { sealed: sealValue(DEK, projectAad(name), value), updated_at: UPDATED_AT, visibility: 'secret' },
]));
// Opening a project entry under its bare name must fail (the AAD binds it to the project).
let projectAadIsBound = false;
try {
  openValue(DEK, 'PROJECT_ONLY', projectSealed.PROJECT_ONLY!.sealed);
} catch {
  projectAadIsBound = true;
}
if (!projectAadIsBound) throw new Error('project AAD did not bind the value');

// Read the written vault back through the Vault class with an in-memory key store.
const scratch = mkdtempSync(join(tmpdir(), 'excubitor-native-fixture-'));
try {
  writeFileSync(join(scratch, 'vault.json'), JSON.stringify(vaultDoc));
  const keyStore = { kind: 'file' as const, load: async () => DEK, save: async () => { throw new Error('fixture key store is read-only'); } };
  const vault = new Vault({ dir: scratch, keyStore });
  const demo = await vault.envFor('demo');
  const expectedDemo = { API_TOKEN: sharedValues.API_TOKEN, MULTI_LINE: sharedValues.MULTI_LINE, UNICODE_VALUE: sharedValues.UNICODE_VALUE };
  if (JSON.stringify(demo?.env) !== JSON.stringify(expectedDemo)) throw new Error('vault read-back failed');
} finally {
  rmSync(scratch, { recursive: true, force: true });
}

const tokenCodes = ['demo', 'concordia', 'pg-local'];
writeFileSync(join(outDir, 'config.enc'), JSON.stringify(configBlob), 'utf8');
writeFileSync(join(outDir, 'vault.json'), `${JSON.stringify(vaultDoc, null, 2)}\n`, 'utf8');
writeFileSync(join(outDir, 'project-entries.json'), `${JSON.stringify({ project_id: projectId, entries: projectSealed }, null, 2)}\n`, 'utf8');
writeFileSync(join(outDir, 'expected.json'), `${JSON.stringify({
  master_secret: MASTER_SECRET,
  dek_hex: DEK.toString('hex'),
  config,
  vault_values: sharedValues,
  vault_env: { demo: { env: { API_TOKEN: sharedValues.API_TOKEN, MULTI_LINE: sharedValues.MULTI_LINE, UNICODE_VALUE: sharedValues.UNICODE_VALUE }, missing: [] }, other: { env: { EMPTY_VALUE: '' }, missing: ['MISSING_NAME'] } },
  project_values: projectValues,
  service_agent_tokens: Object.fromEntries(tokenCodes.map((code) => [code, serviceAgentToken(code, MASTER_SECRET)])),
}, null, 2)}\n`, 'utf8');
process.stdout.write(`wrote fixtures to ${outDir}\n`);
