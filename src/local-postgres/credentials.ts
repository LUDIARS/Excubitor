import { randomBytes } from 'node:crypto';

/** 32 bytes from the CSPRNG, base64url (43 characters, URL-safe, no padding). */
export function generatePassword(): string {
  return randomBytes(32).toString('base64url');
}

/** `postgres://<role>:<password>@127.0.0.1:<port>/<database>`; the port is the catalog's. */
export function databaseUrl(role: string, password: string, port: number, database: string): string {
  if (!Number.isInteger(port) || port < 1 || port > 65535) throw new Error('the port must come from the catalog (pg-local)');
  return `postgres://${encodeURIComponent(role)}:${encodeURIComponent(password)}@127.0.0.1:${port}/${encodeURIComponent(database)}`;
}

/** pgpass line for the superuser, limited to the loopback address and the given port. */
export function pgpassLine(role: string, password: string, port: number): string {
  const escape = (text: string) => text.replace(/\\/g, '\\\\').replace(/:/g, '\\:');
  return `127.0.0.1:${port}:*:${escape(role)}:${escape(password)}\n`;
}
