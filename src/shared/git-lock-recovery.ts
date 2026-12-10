import { lstat } from 'node:fs/promises';
import { win32 } from 'node:path';
import type { ExecResult } from './exec.js';
import { contract } from '@ludiars/log-weaver'; /* augur-inject:import:2ccc2363 */
import augurContract_126221d8 from './git-lock-recovery.contract.js'; /* augur-inject:contract-predicate:f915754d */

const LOCK_CLEAR_TIMEOUT_MS = 30_000;
const WRITES_IN_CWD = new Set(['add', 'branch', 'checkout', 'commit', 'fetch', 'merge', 'reset', 'stash', 'switch', 'update-ref']);
// Only match local lock-acquisition diagnostics, one line at a time.
const LOCK_EXISTS = /^(?:fatal|error): (?:update_ref failed for ref '[^'\r\n]+': )?(?:cannot lock ref '[^'\r\n]+': )?[Uu]nable to create '([^'\r\n]+\.lock)': File exists\.?$/;

type Run = (command: string, args: string[], cwd: string, timeoutMs: number) => Promise<ExecResult>;

export function isGitCommand(command: string): boolean {
  return /(?:^|[/\\])git(?:\.exe)?$/i.test(command);
}

export function structorExecutable(platform: NodeJS.Platform, localAppData: string | undefined): string | null {
  return platform === 'win32' && localAppData && /^[a-z]:[/\\]/i.test(localAppData)
    ? win32.join(localAppData, 'Structor', 'bin', 'structor.exe')
    : null;
}

async function checkoutHasLock(command: string, cwd: string, stderr: string, run: Run): Promise<boolean> {
  const reportedPaths = stderr.split(/\r?\n/).flatMap((line) => {
    const path = LOCK_EXISTS.exec(line)?.[1];
    return path ? [win32.resolve(cwd, path)] : [];
  });
  if (reportedPaths.length === 0) return false;

  const dirs = await run(command, ['rev-parse', '--path-format=absolute', '--git-dir', '--git-common-dir'], cwd, 5_000);
  const [gitDir, commonDir, extra] = dirs.stdout.trimEnd().split(/\r?\n/);
  if (!dirs.ok || !gitDir || !commonDir || extra !== undefined ||
      !win32.isAbsolute(gitDir) || !win32.isAbsolute(commonDir)) return false;

  for (const path of reportedPaths) {
    const local = win32.relative(gitDir, path);
    const shared = win32.relative(commonDir, path);
    const supported = /^(?:index|HEAD)\.lock$/.test(local) ||
      shared === 'packed-refs.lock' || /^refs\\.+\.lock$/.test(shared);
    if (!supported) continue;
    try {
      if ((await lstat(path)).isFile()) return true;
    } catch {
      // The lock may have vanished since Git exited. Require a current file before delegating.
    }
  }
  return false;
}

function refusalReason(stdout: string): string {
  try {
    const response = JSON.parse(stdout) as { error?: { code?: unknown; message?: unknown } } | null;
    const error = response?.error;
    if (typeof error?.code === 'string' && /^[a-z][a-z0-9_]{0,63}$/.test(error.code) &&
        typeof error.message === 'string') {
      // Structor can wrap Git's raw stderr in either of these refusals.
      const message = error.code === 'git_failed' || error.code === 'not_a_repository' ? 'could not inspect the checkout' :
        error.message.replace(/[\x00-\x1f\x7f-\x9f]/g, ' ').slice(0, 400);
      return '[' + error.code + '] ' + message;
    }
  } catch {
    // A malformed response must still be reported as a refusal.
  }
  return 'missing refusal details in CLI response';
}

/**
 * Git may already have changed state before failing. Leave replay to the caller.
 * @implements SPEC-EX-UNIFIED-UPDATE
 */
export async function recoverGitLock(
  command: string, args: string[], cwd: string, failure: ExecResult, run: Run, executable: string | null,
): Promise<ExecResult> {
  if (failure.ok || failure.code === null || !isGitCommand(command) ||
      !WRITES_IN_CWD.has(args[0] ?? '')) return failure;
  if (!await checkoutHasLock(command, cwd, failure.stderr, run)) return failure;
  if (!executable) {
    return { ...failure, code: null, stderr: failure.stderr + '\nStructor unavailable: expected %LOCALAPPDATA%/Structor/bin/structor.exe' };
  }
  const recovered = await run(executable, ['lock', 'clear', cwd, '--json'], cwd, LOCK_CLEAR_TIMEOUT_MS);
  if (recovered.ok) {
    return { ...failure, stderr: failure.stderr + '\nStructor lock check completed. Git command was not retried.' };
  }
  const detail = recovered.code === 3
    ? 'Structor refused lock recovery: ' + refusalReason(recovered.stdout)
    : 'Structor lock recovery failed: ' + (recovered.code === null ? recovered.stderr : 'exit ' + recovered.code);
  return { ...failure, code: recovered.code, stderr: failure.stderr + '\n' + detail };
}
// @ts-expect-error augur-inject
recoverGitLock = contract(recoverGitLock, { ...augurContract_126221d8, contractId: 'C-59', mode: 'observe', sample: 1, where: 'src/shared/git-lock-recovery.ts:72', rule: 'contract-wrap', id: '126221d8' }); /* augur-inject:contract-wrap:126221d8 */
