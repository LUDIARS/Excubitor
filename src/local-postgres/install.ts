import { access, mkdir, mkdtemp, readFile, rename, rm, writeFile } from 'node:fs/promises';
import { dirname, join } from 'node:path';
import { downloadFile, extractZipEntries, sha256File } from './archive.js';
import { INSTALL_MARKER, POSTGRES_RELEASE, type PostgresRelease } from './release.js';
import { contract } from '@ludiars/log-weaver'; /* augur-inject:import:163c5745 */
import augurContract_b06400c5 from './contracts/c-60.contract.js'; /* augur-inject:contract-predicate:b9ed6851 */

export interface InstallOptions {
  /** `<root>\bin\<version>` (see paths.ts). */
  installDir: string;
  release?: PostgresRelease;
  download?: (url: string, dest: string) => Promise<void>;
  digest?: (file: string) => Promise<string>;
  extract?: (archive: string, dest: string, entries: readonly string[]) => Promise<void>;
}

export interface InstallResult { status: 'installed' | 'skipped'; binDir: string }

async function exists(path: string): Promise<boolean> {
  try {
    await access(path);
    return true;
  } catch {
    return false;
  }
}

async function hasAllTools(dir: string, release: PostgresRelease): Promise<boolean> {
  for (const tool of release.tools) {
    if (!await exists(join(dir, release.binDir, tool))) return false;
  }
  return true;
}

async function isInstalled(installDir: string, release: PostgresRelease): Promise<boolean> {
  try {
    const marker = JSON.parse(await readFile(join(installDir, INSTALL_MARKER), 'utf8')) as { version?: string; sha256?: string };
    return marker.version === release.version && marker.sha256 === release.sha256 && await hasAllTools(installDir, release);
  } catch {
    return false;
  }
}

/**
 * Idempotently installs the pinned PostgreSQL binaries. The downloaded zip is
 * untrusted until its SHA-256 matches the pinned value: nothing is extracted before
 * that. Download and extraction happen in a staging folder next to the target, so a
 * failed or tampered download never leaves a half-installed tree.
 *
 * @implements SPEC-EX-LOCAL-POSTGRES
 */
export async function ensurePostgresInstalled(options: InstallOptions): Promise<InstallResult> {
  const {
    installDir, release = POSTGRES_RELEASE,
    download = downloadFile, digest = sha256File, extract = extractZipEntries,
  } = options;
  const binDir = join(installDir, release.binDir);
  if (await isInstalled(installDir, release)) return { status: 'skipped', binDir };

  const parent = dirname(installDir);
  await mkdir(parent, { recursive: true });
  const stage = await mkdtemp(join(parent, `.stage-${release.version}-`));
  try {
    const archive = join(stage, release.asset);
    await download(release.url, archive);
    const actual = await digest(archive);
    if (actual !== release.sha256) {
      throw new Error(`SHA-256 mismatch for ${release.asset}: expected ${release.sha256}, got ${actual}`);
    }
    const extracted = join(stage, 'extracted');
    await mkdir(extracted);
    await extract(archive, extracted, release.entries);
    if (!await hasAllTools(extracted, release)) throw new Error(`server tools not found in ${release.asset}`);
    // A tree without a valid marker is an interrupted install of ours; replace it.
    await rm(installDir, { recursive: true, force: true });
    await rename(extracted, installDir);
    await writeFile(join(installDir, INSTALL_MARKER), `${JSON.stringify({
      version: release.version, asset: release.asset, sha256: release.sha256, installedAt: new Date().toISOString(),
    }, null, 2)}\n`, 'utf8');
    return { status: 'installed', binDir };
  } finally {
    await rm(stage, { recursive: true, force: true });
  }
}
// @ts-expect-error augur-inject
ensurePostgresInstalled = contract(ensurePostgresInstalled, { ...augurContract_b06400c5, contractId: 'C-60', mode: 'observe', sample: 1, where: 'src/local-postgres/install.ts:50', rule: 'contract-wrap', id: 'b06400c5' }); /* augur-inject:contract-wrap:b06400c5 */
