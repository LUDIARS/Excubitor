import { spawn } from 'node:child_process';
import { killProcessTree } from '../shared/kill-tree.js';
import { MAX_LOG_BYTES } from './protocol.js';

export interface BuildInvocation {
  command: string;
  args: string[];
  cwd: string;
  env: NodeJS.ProcessEnv;
  timeoutMs: number;
}

interface BuildProcessResult {
  ok: boolean;
  exitCode: number;
  stdout: string;
  stderr: string;
}

export function runBuildProcess(chunks: Buffer[], deadline: number, now: () => number, signal?: AbortSignal):
  (invocation: BuildInvocation) => Promise<BuildProcessResult> {
  let size = 0;
  return ({ command, args, cwd, env, timeoutMs }) => new Promise((resolve, reject) => {
    if (signal?.aborted) {
      reject(new Error('build_test_interrupted'));
      return;
    }
    const remaining = deadline - now();
    if (remaining <= 0) {
      reject(new Error('request_expired_before_execution'));
      return;
    }
    const group = process.platform !== 'win32';
    const child = spawn(command, args, { cwd, env, shell: false, detached: group, windowsHide: true, stdio: ['ignore', 'pipe', 'pipe'] });
    const terminate = (): void => {
      if (!group) killProcessTree(child);
      else if (child.pid !== undefined) {
        try { process.kill(-child.pid, 'SIGKILL'); } catch { /* process group has exited */ }
      }
    };
    let failure: Error | null = null;
    const stop = (reason: string): void => {
      if (failure) return;
      failure = new Error(reason);
      terminate();
    };
    const timer = setTimeout(() => stop(remaining <= timeoutMs ? 'request_expired_during_execution' : 'build_test_timed_out'),
      Math.min(timeoutMs, remaining));
    const collect = (chunk: Buffer): void => {
      if (failure) return;
      size += chunk.length;
      if (size > MAX_LOG_BYTES) {
        stop('build_log_too_large');
        return;
      }
      chunks.push(chunk);
    };
    child.stdout.on('data', collect);
    child.stderr.on('data', collect);
    const abort = (): void => stop('build_test_interrupted');
    signal?.addEventListener('abort', abort, { once: true });
    child.once('error', () => { failure ??= new Error('build_test_start_failed'); });
    child.once('close', (exitCode) => {
      clearTimeout(timer);
      signal?.removeEventListener('abort', abort);
      if (group) terminate();
      if (failure || exitCode === null) reject(failure ?? new Error('build_test_interrupted'));
      else resolve({ ok: exitCode === 0, exitCode, stdout: '', stderr: '' });
    });
  });
}
