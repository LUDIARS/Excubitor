import { spawn } from 'node:child_process';
import { readdir } from 'node:fs/promises';
import type { Writable } from 'node:stream';
import { programEnv } from '../local-postgres/runners.js';
import { launchWithSecretFiles, type ServiceResult } from '../secret-launcher/launch.js';
import { ensurePrivateDir } from '../secret-launcher/private-dir.js';
import { tcpReady } from '../secret-launcher/readiness.js';
import { parseHashes, renderAcl } from './acl.js';
import { isArchiveInstalled } from './install.js';
import { reapOrphans, type ProcessInfo } from './orphans.js';
import type { GarnetAppPaths } from './paths.js';
import { DOTNET_RUNTIME_RELEASE, GARNET_RELEASE } from './release.js';
import { garnetArgs } from './server-args.js';
import { HASHES_ENTRY, KVS_USERS, type KvsUserDef } from './users.js';

export interface StartOptions {
  paths: GarnetAppPaths;
  /** From the catalog (garnet-app). */
  port: number;
  /** Env Excubitor gave the service; only HASHES_ENTRY and the Windows basics are used. */
  env?: NodeJS.ProcessEnv;
  /** Secret launcher folder override (tests). */
  secretDir?: string;
  readyTimeoutMs?: number;
  stdout?: Writable;
  stderr?: Writable;
  /** Orphan lookup override (tests). */
  listProcesses?: () => Promise<ProcessInfo[]>;
}

/** Which Garnet instance: its launcher name, the Vault entry with the hashes, and its users. */
export interface GarnetInstance {
  /** Secret launcher name (its own folder of temporary files). */
  name: string;
  /** Env (Vault entry bound to the instance) holding the users' password hashes. */
  hashesEntry: string;
  users: readonly KvsUserDef[];
}

/** The app KVS (garnet-app). */
export const APP_INSTANCE: GarnetInstance = Object.freeze({ name: 'garnet-app', hashesEntry: HASHES_ENTRY, users: KVS_USERS });

/**
 * The working folder must be empty before Garnet starts: Garnet runs from memory
 * only, so any file here means persistence was switched on somewhere. Refuse to
 * start rather than run on top of it. Names are reported, contents never read.
 */
export async function assertWorkDirEmpty(workDir: string): Promise<void> {
  const entries = await readdir(workDir);
  if (entries.length > 0) {
    throw new Error(`the garnet-app working folder is not empty (${entries.slice(0, 5).join(', ')}${entries.length > 5 ? ', ...' : ''}); Garnet must not write data to disk`);
  }
}

/**
 * Starts the app KVS: checks the pinned install, keeps the working folder private
 * and empty, ends an orphan of a previous wrapper on the same port, then starts
 * Garnet through the secret launcher with the ACL (password hashes only) in a
 * temporary file that is deleted once the port accepts connections.
 *
 * @implements SPEC-EX-GARNET-APP
 */
export function startGarnetApp(options: StartOptions): Promise<ServiceResult> {
  return startGarnet(options, APP_INSTANCE);
}

/**
 * Starts one memory-only Garnet instance (garnet-app or garnet-test) the same way;
 * only the launcher name, the hashes entry and the users differ.
 *
 * @implements SPEC-EX-GARNET-APP
 */
export async function startGarnet(options: StartOptions, instance: GarnetInstance): Promise<ServiceResult> {
  const { paths, port, env = process.env, readyTimeoutMs = 60_000 } = options;
  if (!await isArchiveInstalled(paths.runtimeDir, DOTNET_RUNTIME_RELEASE) || !await isArchiveInstalled(paths.garnetDir, GARNET_RELEASE)) {
    throw new Error('Garnet is not installed; run `npm run garnet-app -- install` first');
  }
  await ensurePrivateDir(paths.workDir);
  await assertWorkDirEmpty(paths.workDir);
  await reapOrphans(paths.executable, port, { list: options.listProcesses });

  const { hashesEntry, users } = instance;
  const hashes = env[hashesEntry];
  return launchWithSecretFiles({
    name: instance.name,
    secretEnv: [hashesEntry],
    env: { ...programEnv(env), ...(hashes === undefined ? {} : { [hashesEntry]: hashes }) },
    files: [{ key: 'acl', extension: '.acl', render: (secrets) => renderAcl(parseHashes(secrets[hashesEntry]!, users), users) }],
    command: paths.executable,
    args: (files) => garnetArgs({ port, aclFile: files.acl!, workDir: paths.workDir }),
    // Framework-dependent GarnetServer.exe uses the pinned runtime, never a machine-wide one.
    extraEnv: () => ({ DOTNET_ROOT: paths.runtimeDir, DOTNET_ROOT_X64: paths.runtimeDir, DOTNET_MULTILEVEL_LOOKUP: '0' }),
    mode: 'service',
    ready: tcpReady({ port }),
    readyTimeoutMs,
    secretDir: options.secretDir,
    stdout: options.stdout,
    stderr: options.stderr,
    spawnProcess: (command, args, spawnOptions) => spawn(command, args, { ...spawnOptions, cwd: paths.workDir, windowsHide: true }),
  });
}
