import { createHash, createHmac, pbkdf2Sync, randomBytes } from 'node:crypto';

const ITERATIONS = 4096;
const PRINTABLE = /^[\x21-\x7e]{16,}$/;

/**
 * The SCRAM-SHA-256 verifier Postgres stores for a password. `ALTER ROLE ... PASSWORD
 * 'SCRAM-SHA-256$...'` stores it as is, so the plain password never reaches the server
 * (nor its log, nor pg_stat_statements). Only printable ASCII is accepted, which
 * SASLprep leaves unchanged.
 */
export function scramVerifier(password: string, options: { salt?: Buffer; iterations?: number } = {}): string {
  if (!PRINTABLE.test(password)) throw new Error('password must be at least 16 printable ASCII characters without spaces');
  const { salt = randomBytes(16), iterations = ITERATIONS } = options;
  const salted = pbkdf2Sync(password, salt, iterations, 32, 'sha256');
  const clientKey = createHmac('sha256', salted).update('Client Key').digest();
  const storedKey = createHash('sha256').update(clientKey).digest();
  const serverKey = createHmac('sha256', salted).update('Server Key').digest();
  return `SCRAM-SHA-256$${iterations}:${salt.toString('base64')}$${storedKey.toString('base64')}:${serverKey.toString('base64')}`;
}
