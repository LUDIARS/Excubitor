import { access, mkdir, mkdtemp, readFile, rename, rm, writeFile } from 'node:fs/promises';
import { dirname, join } from 'node:path';
import { downloadFile, extractZipEntries, sha256File } from '../local-postgres/archive.js';
import type { GarnetAppPaths } from './paths.js';
import { DOTNET_RUNTIME_RELEASE, GARNET_RELEASE, INSTALL_MARKER, type PinnedArchive } from './release.js';
import { contract } from '@ludiars/log-weaver'; /* augur-inject:import:653b160c */
import augurContract_ba3c56e3 from './contracts/c-63.contract.js'; /* augur-inject:contract-predicate:e96b1493 */

export interface InstallDeps {
  download?: (url: string, dest: string) => Promise<void>;
  digest?: (file: string) => Promise<string>;
  extract?: (archive: string, dest: string, entries: readonly string[]) => Promise<void>;
}

export type InstallStatus = 'installed' | 'skipped';

export interface GarnetAppInstallResult {
  garnet: InstallStatus;
  runtime: InstallStatus;
  executable: string;
  runtimeDir: string;
}

async function exists(path: string): Promise<boolean> {
  try {
    await access(path);
    return true;
  } catch {
    return false;
  }
}

async function hasRequired(dir: string, archive: PinnedArchive): Promise<boolean> {
  for (const file of archive.required) {
    if (!await exists(join(dir, file))) return false;
  }
  return true;
}

export async function isArchiveInstalled(dir: string, archive: PinnedArchive): Promise<boolean> {
  try {
    const marker = JSON.parse(await readFile(join(dir, INSTALL_MARKER), 'utf8')) as { version?: string; sha256?: string };
    return marker.version === archive.version && marker.sha256 === archive.sha256 && await hasRequired(dir, archive);
  } catch {
    return false;
  }
}

/**
 * Idempotently installs one pinned archive into `dir`. The download is untrusted
 * until its SHA-256 matches the pinned value: nothing is extracted before that.
 * Download and extraction happen in a staging folder next to the target, so a
 * failed or tampered download never leaves a half-installed tree.
 */
export async function ensureArchiveInstalled(dir: string, archive: PinnedArchive, deps: InstallDeps = {}): Promise<InstallStatus> {
  const { download = downloadFile, digest = sha256File, extract = extractZipEntries } = deps;
  if (await isArchiveInstalled(dir, archive)) return 'skipped';
  const parent = dirname(dir);
  await mkdir(parent, { recursive: true });
  const stage = await mkdtemp(join(parent, `.stage-${archive.id}-`));
  try {
    const file = join(stage, archive.asset);
    await download(archive.url, file);
    const actual = await digest(file);
    if (actual !== archive.sha256) throw new Error(`SHA-256 mismatch for ${archive.asset}: expected ${archive.sha256}, got ${actual}`);
    const extracted = join(stage, 'extracted');
    await mkdir(extracted);
    await extract(file, extracted, archive.entries);
    if (!await hasRequired(extracted, archive)) throw new Error(`expected files not found in ${archive.asset}`);
    // A tree without a valid marker is an interrupted install of ours; replace it.
    await rm(dir, { recursive: true, force: true });
    await rename(extracted, dir);
    await writeFile(join(dir, INSTALL_MARKER), `${JSON.stringify({
      version: archive.version, asset: archive.asset, sha256: archive.sha256, installedAt: new Date().toISOString(),
    }, null, 2)}\n`, 'utf8');
    return 'installed';
  } finally {
    await rm(stage, { recursive: true, force: true });
  }
}

/**
 * Installs the pinned Garnet server and the .NET runtime it runs on, side by side
 * under `<root>\bin\`. Nothing is installed machine-wide.
 *
 * @implements SPEC-EX-GARNET-APP
 */
export async function ensureGarnetAppInstalled(
  paths: GarnetAppPaths,
  deps: InstallDeps = {},
  releases: { garnet: PinnedArchive; runtime: PinnedArchive } = { garnet: GARNET_RELEASE, runtime: DOTNET_RUNTIME_RELEASE },
): Promise<GarnetAppInstallResult> {
  const runtime = await ensureArchiveInstalled(paths.runtimeDir, releases.runtime, deps);
  const garnet = await ensureArchiveInstalled(paths.garnetDir, releases.garnet, deps);
  return { garnet, runtime, executable: paths.executable, runtimeDir: paths.runtimeDir };
}
// @ts-expect-error augur-inject
ensureGarnetAppInstalled = contract(ensureGarnetAppInstalled, { ...augurContract_ba3c56e3, contractId: 'C-63', mode: 'observe', sample: 1, where: 'src/garnet-app/install.ts:86', rule: 'contract-wrap', id: 'ba3c56e3' }); /* augur-inject:contract-wrap:ba3c56e3 */
