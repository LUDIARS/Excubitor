/**
 * 子プロセスを spawn して stdout を集める軽量ヘルパ (git / taskkill 等の短命コマンド用)。
 * scanner/git.ts の safeExec を共通化したもの。 失敗・timeout は null を返す。
 */

import { spawn } from 'node:child_process';
import { resolve } from 'node:path';

import { killProcessTree } from './kill-tree.js';
import { isGitCommand, recoverGitLock, structorExecutable } from './git-lock-recovery.js';

export interface ExecResult {
  ok: boolean;
  code: number | null;
  stdout: string;
  stderr: string;
}

/** stdout のみ欲しい簡易版。 失敗 (非 0 / error / timeout) は null。 */
export function safeExec(
  cmd: string,
  args: string[],
  cwd: string,
  timeoutMs = 5000,
): Promise<string | null> {
  return execCapture(cmd, args, cwd, timeoutMs).then((r) => (r.ok ? r.stdout : null));
}

/** exit code / stderr も欲しい版。 */
export async function execCapture(
  cmd: string,
  args: string[],
  cwd: string,
  timeoutMs = 15000,
  shell = false,
): Promise<ExecResult> {
  const needsShell = shell || (process.platform === 'win32' && /\.(?:cmd|bat)$/i.test(cmd));
  const canRecover = process.platform === 'win32' && !needsShell && isGitCommand(cmd);
  const directory = canRecover ? resolve(cwd) : cwd;
  const env = spawnEnvFor(cmd);
  const result = await captureProcess(cmd, args, directory, timeoutMs, needsShell, env);
  if (result.ok || !canRecover) return result;
  // Structor discovers the checkout with its own Git environment.
  if (Object.keys(env).some((key) => GIT_REPOSITORY_OVERRIDES.has(key.toUpperCase()))) return result;
  const executable = structorExecutable(process.platform, process.env.LOCALAPPDATA);
  return recoverGitLock(cmd, args, directory, result,
    (command, commandArgs, commandCwd, timeout) => command === cmd
      ? captureProcess(command, commandArgs, commandCwd, timeout, false, env)
      : captureStructor(command, commandArgs, commandCwd, timeout),
    executable);
}

const GIT_REPOSITORY_OVERRIDES = new Set([
  'GIT_DIR', 'GIT_COMMON_DIR', 'GIT_WORK_TREE', 'GIT_INDEX_FILE', 'GIT_NAMESPACE',
  'GIT_CEILING_DIRECTORIES', 'GIT_DISCOVERY_ACROSS_FILESYSTEM', 'GIT_CONFIG',
  'GIT_CONFIG_COUNT', 'GIT_CONFIG_PARAMETERS', 'GIT_CONFIG_GLOBAL', 'GIT_CONFIG_SYSTEM', 'GIT_CONFIG_NOSYSTEM',
]);
const STRUCTOR_ENV_KEYS = new Set(['localappdata', 'path', 'systemroot', 'windir', 'temp', 'tmp', 'userprofile']);
let structorRunning = false;

async function captureStructor(cmd: string, args: string[], cwd: string, timeoutMs: number): Promise<ExecResult> {
  // Structor uses shared scratch paths. Reject overlapping calls and keep the slot until the child closes.
  if (structorRunning) return { ok: false, code: null, stdout: '', stderr: 'another recovery is in progress' };
  const env = Object.fromEntries(Object.entries(normalizedEnv())
    .filter(([key]) => STRUCTOR_ENV_KEYS.has(key.toLowerCase())));
  structorRunning = true;
  try {
    const result = await captureProcess(cmd, args, cwd, timeoutMs, false, env, () => { structorRunning = false; });
    if (result.code !== null) return result;
    const spawnCode = /\b(ENOENT|EACCES|EPERM)\b/.exec(result.stderr)?.[1];
    const detail = result.stderr.endsWith('\n[timeout]') ? 'Structor timed out' :
      spawnCode ? 'could not start Structor (' + spawnCode + ')' : 'Structor terminated without an exit code';
    return { ...result, stderr: detail };
  } catch {
    structorRunning = false;
    return { ok: false, code: null, stdout: '', stderr: 'could not start Structor' };
  }
}

function captureProcess(
  cmd: string, args: string[], cwd: string, timeoutMs: number, shell: boolean, env: NodeJS.ProcessEnv,
  onClose?: () => void,
): Promise<ExecResult> {
  return new Promise((resolveP) => {
    const proc = spawn(cmd, args, { cwd, shell, env, windowsHide: true });
    let stdout = '';
    let stderr = '';
    let settled = false;
    const finish = (r: ExecResult): void => {
      if (settled) return;
      settled = true;
      clearTimeout(timer);
      resolveP(r);
    };
    const timer = setTimeout(() => {
      killProcessTree(proc);
      finish({ ok: false, code: null, stdout, stderr: stderr + '\n[timeout]' });
    }, timeoutMs);
    proc.stdout.setEncoding('utf8').on('data', (chunk: string) => (stdout += chunk));
    proc.stderr.setEncoding('utf8').on('data', (chunk: string) => (stderr += chunk));
    proc.on('error', (err) => finish({ ok: false, code: null, stdout, stderr: err.message }));
    proc.on('close', (code) => {
      onClose?.();
      finish({ ok: code === 0, code, stdout, stderr });
    });
  });
}

/**
 * 子プロセスへ渡す env。 git には `GIT_OPTIONAL_LOCKS=0` を足す。
 *
 * `git status` は読むだけでも index の stat 情報を書き戻すために `.git/index.lock` を取る
 * (optional lock)。 ここは timeout で子を木ごと kill するので、 負荷の高いときに status が
 * 時間切れになると lock を握ったまま死に、 0 バイトの index.lock が残って以後の commit /
 * Revisor の自動マージが「index.lock: File exists」で止まっていた (2026-10-03、 GLAB で 2 回・
 * ほか 7 リポで 9/26 からの残骸)。 optional lock を切っても commit / merge などの必須 lock は
 * 従来どおり取る。
 */
export function spawnEnvFor(cmd: string): NodeJS.ProcessEnv {
  const env = normalizedEnv();
  if (!isGitCommand(cmd)) return env;
  return { ...env, GIT_OPTIONAL_LOCKS: '0' };
}

function normalizedEnv(): NodeJS.ProcessEnv {
  if (process.platform !== 'win32') return process.env;
  const env: NodeJS.ProcessEnv = {};
  let pathKey: string | null = null;
  for (const [key, value] of Object.entries(process.env)) {
    if (key.toLowerCase() === 'path') {
      pathKey ??= key;
      continue;
    }
    env[key] = value;
  }
  const pathValue = process.env.Path ?? process.env.PATH ?? process.env.path;
  if (pathValue != null) env[pathKey ?? 'Path'] = pathValue;
  return env;
}
