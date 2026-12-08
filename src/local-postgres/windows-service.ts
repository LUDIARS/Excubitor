import { execFile } from 'node:child_process';
import { promisify } from 'node:util';
import { system32 } from '../secret-launcher/system-tool.js';

const run = promisify(execFile);

/**
 * Postgres runs as a Windows service under its own virtual account
 * (`NT SERVICE\<name>`): a non-administrator identity only that service has, with
 * no password to manage. The Excubitor user is granted query / start / stop on the
 * service, so it runs the DB without being an administrator.
 */
export const SERVICE_NAME = 'ludiars-pg-local';
export const SERVICE_ACCOUNT = `NT SERVICE\\${SERVICE_NAME}`;

export type ServiceState = 'stopped' | 'start_pending' | 'stop_pending' | 'running' | 'continue_pending' | 'pause_pending' | 'paused' | 'missing' | 'unknown';

const SID = /^S-1-[0-9-]+$/;
const STATES: ReadonlyMap<number, ServiceState> = new Map([
  [1, 'stopped'], [2, 'start_pending'], [3, 'stop_pending'], [4, 'running'],
  [5, 'continue_pending'], [6, 'pause_pending'], [7, 'paused'],
]);
const SERVICE_DOES_NOT_EXIST = 1060;
const ALREADY_RUNNING = 1056;
const NOT_STARTED = 1062;

/** State number from `sc query` output (the numbers are not localized). */
export function parseServiceState(output: string): ServiceState | undefined {
  const match = output.match(/^\s*STATE\s*:\s*([1-7])\b/m);
  return match ? STATES.get(Number(match[1])) : undefined;
}

/**
 * Adds an ACE letting `sid` query, start, stop and interrogate the service
 * (LC RP WP LO RC) to an `sc sdshow` SDDL. Unchanged when already there.
 */
export function grantServiceControl(sddl: string, sid: string): string {
  if (!SID.test(sid)) throw new Error('invalid SID');
  const ace = `(A;;LCRPWPLORC;;;${sid})`;
  const text = sddl.trim();
  if (text.includes(ace)) return text;
  const dacl = text.match(/D:[A-Z]*(?:\([^)]*\))*/);
  if (!dacl) throw new Error('SDDL has no DACL');
  return text.replace(dacl[0], `${dacl[0]}${ace}`);
}

async function sc(args: string[]): Promise<{ code: number; stdout: string }> {
  try {
    const { stdout } = await run(system32('sc.exe'), args, { windowsHide: true });
    return { code: 0, stdout };
  } catch (error) {
    const failure = error as { code?: unknown; stdout?: string };
    return { code: typeof failure.code === 'number' ? failure.code : 1, stdout: failure.stdout ?? '' };
  }
}

export async function queryService(name = SERVICE_NAME): Promise<ServiceState> {
  const { code, stdout } = await sc(['query', name]);
  if (code === SERVICE_DOES_NOT_EXIST) return 'missing';
  if (code !== 0) throw new Error(`sc query failed (exit ${code})`);
  return parseServiceState(stdout) ?? 'unknown';
}

export async function startService(name = SERVICE_NAME): Promise<void> {
  const { code } = await sc(['start', name]);
  if (code !== 0 && code !== ALREADY_RUNNING) throw new Error(`sc start failed (exit ${code})`);
}

/** Clean shutdown through the service control manager (pg_ctl's fast stop). */
export async function stopService(name = SERVICE_NAME): Promise<void> {
  const { code } = await sc(['stop', name]);
  if (code !== 0 && code !== NOT_STARTED) throw new Error(`sc stop failed (exit ${code})`);
}
