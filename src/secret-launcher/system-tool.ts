import { execFile } from 'node:child_process';
import { join } from 'node:path';
import { promisify } from 'node:util';

const run = promisify(execFile);

/**
 * Resolves a Windows system tool by its System32 path, so a same-named program
 * earlier on PATH (Git Bash, a repository checkout) is never picked up.
 */
export function system32(tool: string): string {
  return join(process.env.SystemRoot ?? 'C:\\Windows', 'System32', tool);
}

/** Runs a System32 tool without a shell and returns its stdout. */
export async function runSystemTool(tool: string, args: readonly string[]): Promise<string> {
  const { stdout } = await run(system32(tool), [...args], { windowsHide: true });
  return stdout;
}
