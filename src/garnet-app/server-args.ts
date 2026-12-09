import { contract } from '@ludiars/log-weaver'; /* augur-inject:import:f723133d */
import augurContract_47ab6478 from './contracts/c-64.contract.js'; /* augur-inject:contract-predicate:cda58417 */
/** Main-log memory cap (`-m`). Garnet's default is 16g; data past the cap is dropped, never written out. */
export const MEMORY_LIMIT = '256m';
/** Hash index start size (`-i`) and the most it may grow to. */
export const INDEX_SIZE = '32m';
export const INDEX_MAX_SIZE = '128m';
/** Seconds between background sweeps that drop expired keys and expired hash fields from memory. */
export const EXPIRY_SCAN_SECONDS = '60';

/**
 * Options that would make Garnet write data to disk, run scripts or load code. None
 * of them is passed; the contract and the tests check the argument list for them.
 */
export const FORBIDDEN_OPTIONS: readonly string[] = Object.freeze([
  '--aof', '--storage-tier', '--recover', '-r', '--checkpoint-freq', '--on-demand-checkpoint', '--readcache',
  '--file-logger', '--logdir', '-l', '--lua', '--cluster', '--config-import-path', '--config-export-path',
  '--enable-debug-command', '--enable-module-command', '--extension-bin-paths', '--loadmodulecs',
  '--use-azure-storage', '--password', '--unixsocket',
]);

export interface GarnetArgsInput {
  /** From the catalog (garnet-app). */
  port: number;
  /** Path of the ACL file written by the secret launcher. */
  aclFile: string;
  /**
   * Working folder; also given as the checkpoint folder so any accidental write lands
   * where the tests look. (`--logdir` is refused by Garnet without the storage tier.)
   */
  workDir: string;
}

/**
 * GarnetServer arguments for the app KVS: loopback only, ACL authentication from a
 * file, memory only (no AOF, no checkpoints, no storage tier, no recovery), a fixed
 * memory cap, Lua off. Only file paths appear here, never a password or hash.
 *
 * @implements SPEC-EX-GARNET-APP
 */
export function garnetArgs({ port, aclFile, workDir }: GarnetArgsInput): string[] {
  if (!Number.isInteger(port) || port < 1 || port > 65535) throw new Error('the port must come from the catalog (garnet-app)');
  return [
    '--bind', '127.0.0.1',
    '--port', String(port),
    '--memory', MEMORY_LIMIT,
    '--index', INDEX_SIZE,
    '--index-max-size', INDEX_MAX_SIZE,
    '--auth', 'Acl',
    '--acl-file', aclFile,
    '--checkpointdir', workDir,
    '--expired-key-deletion-scan-freq', EXPIRY_SCAN_SECONDS,
    '--expired-object-collection-freq', EXPIRY_SCAN_SECONDS,
    '--logger-level', 'Warning',
  ];
}
// @ts-expect-error augur-inject
garnetArgs = contract(garnetArgs, { ...augurContract_47ab6478, contractId: 'C-64', mode: 'observe', sample: 1, where: 'src/garnet-app/server-args.ts:36', rule: 'contract-wrap', id: '47ab6478' }); /* augur-inject:contract-wrap:47ab6478 */
