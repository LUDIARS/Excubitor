import { constants } from 'node:fs';
import { link, lstat, mkdir, mkdtemp, open, readFile, realpath, rm, writeFile } from 'node:fs/promises';
import { isAbsolute, join, relative, sep } from 'node:path';
import { z } from 'zod';
import { BuildRequest, Digest, MAX_INPUT_BYTES, MAX_LOG_BYTES, verifyBuildInput, type BuildPayload } from './protocol.js';
import type { DispatchReceipt } from './dispatch-policy.js';

export async function privateDirectory(root: string): Promise<string> {
  if (!isAbsolute(root)) throw new Error('build_path_must_be_absolute');
  await mkdir(root, { recursive: true, mode: 0o700 });
  return mkdtemp(join(root, 'build-'));
}

export async function readBuildFile(path: string, limit: number): Promise<Buffer> {
  const stat = await lstat(path);
  if (!stat.isFile() || stat.size > limit) throw new Error('invalid_build_file');
  const file = await open(path, constants.O_RDONLY | (constants.O_NOFOLLOW ?? 0));
  try {
    const bytes = Buffer.alloc(stat.size + 1);
    let offset = 0;
    while (offset < bytes.length) {
      const { bytesRead } = await file.read(bytes, offset, bytes.length - offset, offset);
      if (bytesRead === 0) break;
      offset += bytesRead;
    }
    if (offset !== stat.size) throw new Error('build_file_changed');
    return bytes.subarray(0, offset);
  } finally {
    await file.close();
  }
}

function validateManifest(request: BuildRequest, normalizeInput: (path: string) => string): void {
  const paths = new Set<string>();
  let total = 0;
  for (const entry of request.inputs) {
    const key = entry.path.normalize('NFC').toLowerCase();
    if (normalizeInput(entry.path) !== entry.path || paths.has(key) ||
        entry.path.split('/').some((part) => /[<>:"\\|?*\x00-\x1f]|[. ]$/u.test(part) ||
          part.toLowerCase() === '.git' || /^(?:con|prn|aux|nul|com[1-9]|lpt[1-9])(?:\.|$)/i.test(part))) {
      throw new Error('invalid_build_input_path');
    }
    paths.add(key);
    total += entry.size;
    if (total > MAX_INPUT_BYTES) throw new Error('build_inputs_too_large');
  }
}

export async function readOutbox(exchange: string, request: BuildRequest, raw: unknown, digest: string,
  normalizeInput: (path: string) => string): Promise<BuildPayload> {
  validateManifest(request, normalizeInput);
  const root = await realpath(join(exchange, 'outbox', request.requestId, 'inputs'));
  const outbox = await realpath(join(exchange, 'outbox'));
  if (root !== join(outbox, request.requestId, 'inputs')) throw new Error('invalid_build_input_root');
  const files: string[] = [];
  for (const entry of request.inputs) {
    const path = join(root, ...entry.path.split('/'));
    const resolved = await realpath(path);
    const fromRoot = relative(root, resolved);
    if (resolved !== path || fromRoot.startsWith('..' + sep) || isAbsolute(fromRoot)) throw new Error('invalid_build_input_path');
    const bytes = await readBuildFile(path, entry.size);
    if (!verifyBuildInput(entry, bytes)) throw new Error('build_input_mismatch');
    files.push(bytes.toString('base64'));
  }
  return { request: raw, digest, files };
}

export function decodeBuildBytes(encoded: string, limit: number): Buffer {
  if (encoded.length > Math.ceil(limit / 3) * 4) throw new Error('build_file_too_large');
  const bytes = Buffer.from(encoded, 'base64');
  if (bytes.length > limit || bytes.toString('base64') !== encoded) throw new Error('invalid_build_file_encoding');
  return bytes;
}

export async function stageBuild(root: string, request: BuildRequest, payload: BuildPayload,
  normalizeInput: (path: string) => string): Promise<string> {
  validateManifest(request, normalizeInput);
  if (request.inputs.length !== payload.files.length) throw new Error('invalid_build_inputs');
  const directory = await privateDirectory(root);
  try {
    const inputs = join(directory, 'inputs');
    for (const [index, entry] of request.inputs.entries()) {
      const bytes = decodeBuildBytes(payload.files[index]!, entry.size);
      if (!verifyBuildInput(entry, bytes)) throw new Error('build_input_mismatch');
      const path = join(inputs, ...entry.path.split('/'));
      await mkdir(join(path, '..'), { recursive: true, mode: 0o700 });
      await writeFile(path, bytes, { flag: 'wx', mode: 0o600 });
    }
    await writeFile(join(directory, 'request.json'), JSON.stringify(payload.request), { mode: 0o600 });
    return directory;
  } catch (error) {
    await rm(directory, { recursive: true });
    throw error;
  }
}

const Receipt = z.object({ peerId: z.string().min(1), digest: Digest });

export async function readReceipt(exchange: string, id: string): Promise<DispatchReceipt | null> {
  try {
    return Receipt.parse(JSON.parse(await readFile(join(exchange, 'dispatch', id + '.json'), 'utf8')));
  } catch (error) {
    if ((error as NodeJS.ErrnoException).code === 'ENOENT') return null;
    throw error;
  }
}

// Publish the complete receipt atomically without replacing an earlier sender's receipt.
export async function claimDispatch(exchange: string, id: string, receipt: DispatchReceipt): Promise<boolean> {
  const root = join(exchange, 'dispatch');
  const temporary = await privateDirectory(root);
  const file = join(temporary, 'receipt.json');
  try {
    await writeFile(file, JSON.stringify(receipt), { mode: 0o600, flush: true });
    await link(file, join(root, id + '.json'));
    return true;
  } catch (error) {
    if ((error as NodeJS.ErrnoException).code === 'EEXIST') return false;
    throw error;
  } finally {
    await rm(temporary, { recursive: true });
  }
}

export async function readBuildResult(directory: string): Promise<{ result: unknown; log: string }> {
  const result: unknown = JSON.parse((await readBuildFile(join(directory, 'result.json'), 256 * 1024)).toString('utf8'));
  const log = await readBuildFile(join(directory, 'build.log'), MAX_LOG_BYTES);
  return { result, log: log.toString('base64') };
}
