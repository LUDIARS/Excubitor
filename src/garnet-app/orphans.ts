import { execFile } from 'node:child_process';
import { resolve } from 'node:path';
import { promisify } from 'node:util';
import { system32 } from '../secret-launcher/system-tool.js';

const run = promisify(execFile);

export interface ProcessInfo { pid: number; executablePath: string | null; commandLine: string | null }

/** GarnetServer.exe processes with their executable path and command line (Windows). */
export async function listGarnetProcesses(): Promise<ProcessInfo[]> {
  if (process.platform !== 'win32') return [];
  const script = "@(Get-CimInstance Win32_Process -Filter \"Name='GarnetServer.exe'\" | ForEach-Object { [pscustomobject]@{ pid = $_.ProcessId; executablePath = $_.ExecutablePath; commandLine = $_.CommandLine } }) | ConvertTo-Json -Compress";
  const { stdout } = await run(system32('WindowsPowerShell\\v1.0\\powershell.exe'), ['-NoProfile', '-NonInteractive', '-Command', script], { windowsHide: true });
  const text = stdout.trim();
  if (!text) return [];
  const parsed = JSON.parse(text) as ProcessInfo | ProcessInfo[];
  return Array.isArray(parsed) ? parsed : [parsed];
}

/**
 * A garnet-app server left running by a wrapper that died without its tree being
 * killed: same executable and the same `--port`. Another instance of the same
 * binary on a different port (a test instance) is not ours.
 */
export function isOrphanOf(info: ProcessInfo, executable: string, port: number): boolean {
  if (!info.executablePath || resolve(info.executablePath).toLowerCase() !== resolve(executable).toLowerCase()) return false;
  const tokens = (info.commandLine ?? '').split(/\s+/);
  const index = tokens.indexOf('--port');
  return index >= 0 && tokens[index + 1] === String(port);
}

async function killPid(pid: number): Promise<void> {
  await run(system32('taskkill.exe'), ['/PID', String(pid), '/T', '/F'], { windowsHide: true });
}

/** Ends orphaned garnet-app servers so the port is free; it holds nothing that must survive. */
export async function reapOrphans(
  executable: string,
  port: number,
  deps: { list?: () => Promise<ProcessInfo[]>; kill?: (pid: number) => Promise<void> } = {},
): Promise<number[]> {
  const { list = listGarnetProcesses, kill = killPid } = deps;
  const orphans = (await list()).filter((info) => isOrphanOf(info, executable, port));
  for (const info of orphans) await kill(info.pid);
  return orphans.map((info) => info.pid);
}
