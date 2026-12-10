import { describe, expect, it, vi } from 'vitest';
import type { ExecResult } from './exec.js';
import { lstat } from 'node:fs/promises';
import { recoverGitLock, structorExecutable } from './git-lock-recovery.js';

vi.mock('node:fs/promises', () => ({
  lstat: vi.fn(async () => ({ isFile: () => true })),
}));

const repo = 'C:/workspace/example';
const executable = 'C:/profile/Structor/bin/structor.exe';
const failure: ExecResult = {
  ok: false, code: 128, stdout: '',
  stderr: "fatal: Unable to create 'C:/workspace/example/.git/index.lock': File exists.",
};
const gitDirs: ExecResult = {
  ok: true, code: 0, stdout: `${repo}/.git\n${repo}/.git\n`, stderr: '',
};

describe('Git lock recovery through Structor', () => {
  it('resolves Structor only from a drive-qualified Windows profile', () => {
    expect(structorExecutable('win32', 'C:/profile')).toBe('C:\\profile\\Structor\\bin\\structor.exe');
    expect(structorExecutable('win32', 'C:profile')).toBeNull();
    expect(structorExecutable('win32', '/profile')).toBeNull();
    expect(structorExecutable('linux', '/profile')).toBeNull();
  });

  it('delegates a lock collision once and preserves the failed Git operation', async () => {
    const run = vi.fn<(command: string, args: string[], cwd: string, timeout: number) => Promise<ExecResult>>()
      .mockResolvedValueOnce(gitDirs)
      .mockResolvedValueOnce({ ok: true, code: 0, stdout: '{}', stderr: '' });
    const result = await recoverGitLock('git.exe', ['merge', '--ff-only', 'origin/main'], repo, failure, run, executable);
    expect(run).toHaveBeenCalledTimes(2);
    expect(run).toHaveBeenNthCalledWith(1, 'git.exe',
      ['rev-parse', '--path-format=absolute', '--git-dir', '--git-common-dir'], repo, 5_000);
    expect(run).toHaveBeenNthCalledWith(2, executable, ['lock', 'clear', repo, '--json'], repo, 30_000);
    expect(result).toMatchObject({ ok: false, code: 128, stderr: expect.stringContaining('Git command was not retried') });
  });

  it('returns the structured refusal when a ref lock is still held', async () => {
    const run = vi.fn(async (): Promise<ExecResult> => ({
      ok: false, code: 3, stdout: '{"ok":false,"error":{"code":"lock_held","message":"another process holds the lock"}}', stderr: '',
    })).mockResolvedValueOnce(gitDirs);
    const refFailure = {
      ...failure,
      stderr: `error: cannot lock ref 'refs/remotes/origin/main': Unable to create '${repo}/.git/refs/remotes/origin/main.lock': File exists.\r\n`,
    };
    const result = await recoverGitLock('git', ['fetch', 'origin'], repo, refFailure, run, executable);
    expect(result).toMatchObject({ ok: false, code: 3, stderr: expect.stringContaining('[lock_held] another process holds the lock') });
  });

  it('reports both an unconfigured path and a missing executable', async () => {
    const run = vi.fn(async (): Promise<ExecResult> => ({ ok: false, code: null, stdout: '', stderr: 'could not start Structor (ENOENT)' }))
      .mockResolvedValueOnce(gitDirs);
    const unavailable = await recoverGitLock('git', ['add', '.'], repo, failure, run, null);
    expect(unavailable).toMatchObject({ ok: false, code: null, stderr: expect.stringContaining('Structor unavailable') });
    expect(run).toHaveBeenCalledTimes(1);
    run.mockResolvedValueOnce(gitDirs);
    const missing = await recoverGitLock('git', ['add', '.'], repo, failure, run, executable);
    expect(missing).toMatchObject({ ok: false, code: null, stderr: expect.stringContaining('ENOENT') });
  });

  it('checks the shared ref directory in a linked checkout', async () => {
    const commonDir = 'C:/workspace/primary/.git';
    const run = vi.fn(async (): Promise<ExecResult> => ({ ok: true, code: 0, stdout: '{}', stderr: '' }))
      .mockResolvedValueOnce({ ...gitDirs, stdout: `${commonDir}/worktrees/example\n${commonDir}\n` });
    const refFailure = {
      ...failure,
      stderr: `fatal: update_ref failed for ref 'refs/heads/main': cannot lock ref 'refs/heads/main': unable to create '${commonDir}/refs/heads/main.lock': File exists.`,
    };
    await recoverGitLock('git', ['update-ref', 'refs/heads/main', 'HEAD'], repo, refFailure, run, executable);
    expect(run).toHaveBeenLastCalledWith(executable, ['lock', 'clear', repo, '--json'], repo, 30_000);
  });

  it('reports inspection failure without copying the child Git diagnostic', async () => {
    const run = vi.fn(async (): Promise<ExecResult> => ({
      ok: false, code: 3, stdout: '{"error":{"code":"git_failed","message":"raw child output"}}', stderr: '',
    })).mockResolvedValueOnce(gitDirs);
    const result = await recoverGitLock('git', ['fetch'], repo, failure, run, executable);
    expect(result.stderr).toContain('[git_failed] could not inspect the checkout');
    expect(result.stderr).not.toContain('raw child output');
  });

  it('skips a nested checkout, a vanished lock, and a path outside the supported lock locations', async () => {
    const run = vi.fn(async () => gitDirs);
    const paths = ['.git/modules/child/index.lock', '.git/index.lock', '.git/refs/../../outside.lock'];
    for (const path of paths) {
      if (path === '.git/index.lock') vi.mocked(lstat).mockRejectedValueOnce(new Error('ENOENT'));
      const sample = { ...failure, stderr: `fatal: Unable to create '${repo}/${path}': File exists.` };
      expect(await recoverGitLock('git', ['fetch'], repo, sample, run, executable)).toBe(sample);
    }
    expect(run).toHaveBeenCalledTimes(paths.length);
  });

  it('leaves reads, remote messages, unrelated errors and timeouts alone', async () => {
    const run = vi.fn(async () => ({ ok: true, code: 0, stdout: '', stderr: '' }));
    const samples: [string[], ExecResult][] = [
      [['status'], failure],
      [['-C', 'another-checkout', 'commit'], failure],
      [['fetch'], { ...failure, stderr: 'remote: ' + failure.stderr }],
      [['fetch'], { ...failure, stderr: 'remote: progress\r' + failure.stderr }],
      [['fetch'], { ...failure, stderr: 'fatal: authentication failed' }],
      [['merge'], { ...failure, code: null, stderr: failure.stderr + '\n[timeout]' }],
    ];
    for (const [args, result] of samples) {
      expect(await recoverGitLock('git', args, repo, result, run, executable)).toBe(result);
    }
    expect(run).not.toHaveBeenCalled();
  });
});
