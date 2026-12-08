import { chmod, mkdir, mkdtemp, readFile, rm, stat } from 'node:fs/promises';
import { homedir, tmpdir } from 'node:os';
import { join } from 'node:path';
import { runSystemTool } from './system-tool.js';

const NAME_PATTERN = /^[a-z0-9][a-z0-9-]{0,62}$/;

/** Validates a launch name; it becomes part of a directory name. */
export function assertLaunchName(name: string): void {
  if (typeof name !== 'string' || !NAME_PATTERN.test(name)) {
    throw new Error("launch name must be lowercase letters, digits and '-' (max 63)");
  }
}

/**
 * Default place for temporary secret files: per OS user, outside any repository.
 * Windows: %LOCALAPPDATA%\LUDIARS\secret-launch\<name>.
 */
export function defaultSecretDir(name: string, env: NodeJS.ProcessEnv = process.env, platform: NodeJS.Platform = process.platform): string {
  assertLaunchName(name);
  if (platform === 'win32') {
    return join(env.LOCALAPPDATA ?? join(homedir(), 'AppData', 'Local'), 'LUDIARS', 'secret-launch', name);
  }
  return join(env.XDG_RUNTIME_DIR ?? join(homedir(), '.local', 'state'), 'ludiars', 'secret-launch', name);
}

/** SID of the OS user running this process (Windows). */
export async function currentUserSid(): Promise<string> {
  const out = await runSystemTool('whoami.exe', ['/user', '/fo', 'csv', '/nh']);
  const sid = out.trim().split(',').at(-1)?.replace(/"/g, '');
  if (!sid || !/^S-1-[0-9-]+$/.test(sid)) throw new Error('could not read the current user SID');
  return sid;
}

export interface DirAce { type: string; flags: string; rights: string; sid: string }

/** Reads a directory's DACL as SDDL ACEs via `icacls /save` (SID based, independent of the display language). */
export async function readDirAces(dir: string): Promise<{ protectedDacl: boolean; aces: DirAce[] }> {
  const work = await mkdtemp(join(tmpdir(), 'acl-read-'));
  try {
    const saved = join(work, 'acl.txt');
    await runSystemTool('icacls.exe', [dir, '/save', saved, '/q']);
    const text = (await readFile(saved)).toString('utf16le').replace(/^﻿/, '');
    const sddl = text.split(/\r?\n/)[1] ?? '';
    const dacl = sddl.match(/D:([A-Z]*)((?:\([^)]*\))*)/);
    if (!dacl) throw new Error('no DACL in icacls output');
    const aces = [...(dacl[2] ?? '').matchAll(/\(([^)]*)\)/g)].map(([, ace]) => {
      const [type = '', flags = '', rights = '', , , sid = ''] = (ace ?? '').split(';');
      return { type, flags, rights, sid };
    });
    return { protectedDacl: (dacl[1] ?? '').includes('P'), aces };
  } finally {
    await rm(work, { recursive: true, force: true });
  }
}

async function restrictWindows(dir: string): Promise<void> {
  const sid = await currentUserSid();
  // Drop inherited entries and grant full control to this user only (inherited by files).
  await runSystemTool('icacls.exe', [dir, '/inheritance:r', '/grant:r', `*${sid}:(OI)(CI)F`, '/q']);
  const { protectedDacl, aces } = await readDirAces(dir);
  const only = aces[0];
  if (!protectedDacl || aces.length !== 1 || only?.type !== 'A' || only.sid !== sid) {
    throw new Error('secret directory ACL is not limited to the launching user');
  }
}

async function restrictPosix(dir: string): Promise<void> {
  await chmod(dir, 0o700);
  const info = await stat(dir);
  if ((info.mode & 0o077) !== 0 || (process.getuid && info.uid !== process.getuid())) {
    throw new Error('secret directory is not private to the launching user');
  }
}

/**
 * Creates (if needed) the directory for temporary secret files and limits its ACL
 * to the launching user. Re-applied on every launch, so a loosened ACL is fixed.
 */
export async function ensurePrivateDir(dir: string, platform: NodeJS.Platform = process.platform): Promise<string> {
  await mkdir(dir, { recursive: true, mode: 0o700 });
  if (platform === 'win32') await restrictWindows(dir);
  else await restrictPosix(dir);
  return dir;
}
