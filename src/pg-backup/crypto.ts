/**
 * Encryption of the backup files: AES-256-GCM in independently authenticated chunks,
 * so a restore can stream the dump into pg_restore and still never pass on a byte
 * that has not been authenticated.
 *
 *   header (32 bytes) = "LDPGBK01" | key id (8) | nonce prefix (7) | 0 | chunk size (u32 BE) | 0 0 0 0
 *   chunk             = length (u32 BE) | ciphertext | GCM tag (16)
 *   nonce             = nonce prefix (7) | chunk counter (u32 BE) | 1 on the last chunk else 0
 *
 * Every chunk authenticates the header as additional data. The counter in the nonce
 * rejects reordered or dropped chunks, the last-chunk flag rejects a truncated file,
 * and bytes after the last chunk are refused.
 */
import { createCipheriv, createDecipheriv, createHash, randomBytes } from 'node:crypto';
import { Transform, type TransformCallback } from 'node:stream';

const MAGIC = Buffer.from('LDPGBK01', 'ascii');
const HEADER_BYTES = 32;
const TAG_BYTES = 16;
const KEY_BYTES = 32;
export const DEFAULT_CHUNK_BYTES = 1024 * 1024;
const MAX_CHUNK_BYTES = 16 * 1024 * 1024;

/** 32 bytes from the CSPRNG, base64url: the value kept in Vault. */
export function generateBackupKey(): string {
  return randomBytes(KEY_BYTES).toString('base64url');
}

/** Decodes a Vault value; anything but exactly 32 bytes of base64url is refused (the value is never quoted). */
export function parseBackupKey(text: string | undefined): Buffer {
  if (!text || !/^[A-Za-z0-9_-]{43}$/.test(text)) throw new Error('the backup encryption key is missing or malformed');
  const material = Buffer.from(text, 'base64url');
  if (material.length !== KEY_BYTES) throw new Error('the backup encryption key is missing or malformed');
  return material;
}

/** Public 8-byte id of a key (hex), written in the header so a restore picks the right one. */
export function backupKeyId(material: Buffer): string {
  return createHash('sha256').update('ludiars-pg-backup-key-id\0').update(material).digest().subarray(0, 8).toString('hex');
}

function nonce(prefix: Buffer, counter: number, last: boolean): Buffer {
  const value = Buffer.alloc(12);
  prefix.copy(value, 0);
  value.writeUInt32BE(counter, 7);
  value[11] = last ? 1 : 0;
  return value;
}

export function createEncryptStream(material: Buffer, chunkBytes = DEFAULT_CHUNK_BYTES): Transform {
  if (material.length !== KEY_BYTES) throw new Error('the backup encryption key must be 32 bytes');
  if (!Number.isInteger(chunkBytes) || chunkBytes < 1 || chunkBytes > MAX_CHUNK_BYTES) throw new Error('bad chunk size');
  const prefix = randomBytes(7);
  const header = Buffer.alloc(HEADER_BYTES);
  MAGIC.copy(header, 0);
  Buffer.from(backupKeyId(material), 'hex').copy(header, 8);
  prefix.copy(header, 16);
  header.writeUInt32BE(chunkBytes, 24);
  let pending: Buffer[] = [];
  let pendingBytes = 0;
  let counter = 0;
  let headerSent = false;

  const seal = (plain: Buffer, last: boolean): Buffer => {
    if (counter > 0xffffffff) throw new Error('backup too large for one file');
    const cipher = createCipheriv('aes-256-gcm', material, nonce(prefix, counter, last));
    cipher.setAAD(header);
    const body = Buffer.concat([cipher.update(plain), cipher.final()]);
    counter += 1;
    const length = Buffer.alloc(4);
    length.writeUInt32BE(body.length, 0);
    return Buffer.concat([length, body, cipher.getAuthTag()]);
  };

  return new Transform({
    transform(chunk: Buffer, _encoding, done: TransformCallback) {
      try {
        if (!headerSent) {
          this.push(header);
          headerSent = true;
        }
        pending.push(chunk);
        pendingBytes += chunk.length;
        // Keep at least one byte back: the last chunk is only known at the end.
        while (pendingBytes > chunkBytes) {
          const all = Buffer.concat(pending);
          this.push(seal(all.subarray(0, chunkBytes), false));
          pending = [all.subarray(chunkBytes)];
          pendingBytes = pending[0]!.length;
        }
        done();
      } catch (error) {
        done(error as Error);
      }
    },
    flush(done: TransformCallback) {
      try {
        if (!headerSent) this.push(header);
        this.push(seal(Buffer.concat(pending), true));
        pending = [];
        done();
      } catch (error) {
        done(error as Error);
      }
    },
  });
}

/** Reads the key id from a file header (to tell which key a generation needs). */
export function headerKeyId(header: Buffer): string {
  if (header.length < HEADER_BYTES || !header.subarray(0, 8).equals(MAGIC)) throw new Error('not a pg-backup file');
  return header.subarray(8, 16).toString('hex');
}

/**
 * Decrypts a backup file. `keys` are every key that may have written it (the current
 * one and the one before a rotation); the header's key id picks one. Output is
 * released one authenticated chunk at a time.
 */
export function createDecryptStream(keys: readonly Buffer[]): Transform {
  const byId = new Map(keys.map((material) => [backupKeyId(material), material]));
  let buffer = Buffer.alloc(0);
  let header: Buffer | undefined;
  let material: Buffer | undefined;
  let prefix: Buffer | undefined;
  let chunkBytes = 0;
  let counter = 0;
  let finished = false;

  const open = (body: Buffer, tag: Buffer, last: boolean): Buffer => {
    const decipher = createDecipheriv('aes-256-gcm', material!, nonce(prefix!, counter, last));
    decipher.setAAD(header!);
    decipher.setAuthTag(tag);
    const plain = Buffer.concat([decipher.update(body), decipher.final()]);
    counter += 1;
    return plain;
  };

  return new Transform({
    transform(chunk: Buffer, _encoding, done: TransformCallback) {
      try {
        buffer = Buffer.concat([buffer, chunk]);
        if (!header) {
          if (buffer.length < HEADER_BYTES) return done();
          header = Buffer.from(buffer.subarray(0, HEADER_BYTES));
          const id = headerKeyId(header);
          material = byId.get(id);
          if (!material) throw new Error('no key in Vault matches this backup (it was written with a key that has been removed)');
          prefix = header.subarray(16, 23);
          chunkBytes = header.readUInt32BE(24);
          if (chunkBytes < 1 || chunkBytes > MAX_CHUNK_BYTES) throw new Error('not a pg-backup file');
          buffer = buffer.subarray(HEADER_BYTES);
        }
        for (;;) {
          if (buffer.length < 4) break;
          const length = buffer.readUInt32BE(0);
          if (length > chunkBytes) throw new Error('the backup file is damaged');
          if (finished) throw new Error('the backup file has data after its last chunk');
          const frame = 4 + length + TAG_BYTES;
          if (buffer.length < frame) break;
          const body = buffer.subarray(4, 4 + length);
          const tag = buffer.subarray(4 + length, frame);
          let plain: Buffer;
          try {
            plain = open(body, tag, false);
          } catch {
            try {
              plain = open(body, tag, true);
              finished = true;
            } catch {
              throw new Error('the backup file failed authentication (damaged, altered or reordered)');
            }
          }
          buffer = buffer.subarray(frame);
          if (plain.length > 0) this.push(plain);
        }
        if (finished && buffer.length > 0) throw new Error('the backup file has data after its last chunk');
        done();
      } catch (error) {
        done(error as Error);
      }
    },
    flush(done: TransformCallback) {
      if (!header) return done(new Error('not a pg-backup file'));
      if (!finished || buffer.length > 0) return done(new Error('the backup file is truncated'));
      done();
    },
  });
}
