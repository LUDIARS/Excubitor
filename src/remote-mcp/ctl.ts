/**
 * リモート MCP のローカル操作 CLI (同じ PC の OS アカウントから DB を直接操作する)。
 *
 *   npm run remote-mcp:ctl -- status       停止スイッチと有効な token 数
 *   npm run remote-mcp:ctl -- disable      全リクエストを 503 にする (サーバ再起動不要)
 *   npm run remote-mcp:ctl -- enable
 *   npm run remote-mcp:ctl -- revoke-all   発行済みの token をすべて失効させる
 *
 * 公開面 (HTTP) からは呼べない。結果は stdout に JSON 1 行。
 *
 * @implements SPEC-EX-REMOTE-MCP-DUET
 */

import { resolve } from 'node:path';

import { DEFAULT_RUNTIME_CONFIG_PATH, readRuntimeConfig } from '../catalog/runtime-config.js';
import { TokenStore } from './token-store.js';

const COMMANDS = ['status', 'disable', 'enable', 'revoke-all'] as const;
type Command = (typeof COMMANDS)[number];

function dbPath(): string {
  const section = readRuntimeConfig(DEFAULT_RUNTIME_CONFIG_PATH).remote_mcp as { db_path?: unknown } | undefined;
  const path = typeof section?.db_path === 'string' && section.db_path ? section.db_path : 'data/remote-mcp.sqlite';
  return resolve(process.cwd(), path);
}

function run(command: Command): Record<string, unknown> {
  // ttl は発行しないので使われない。
  const store = new TokenStore(dbPath(), { accessTtlSec: 600, refreshTtlSec: 3600 });
  try {
    if (command === 'disable') store.setDisabled(true);
    if (command === 'enable') store.setDisabled(false);
    const revoked = command === 'revoke-all' ? store.revokeAll() : undefined;
    return { ok: true, command, disabled: store.isDisabled(), active: store.countActive(), ...(revoked != null ? { revoked } : {}) };
  } finally {
    store.close();
  }
}

const command = process.argv[2];
if (!COMMANDS.includes(command as Command)) {
  process.stderr.write(`usage: remote-mcp:ctl <${COMMANDS.join('|')}>\n`);
  process.exitCode = 2;
} else {
  process.stdout.write(`${JSON.stringify(run(command as Command))}\n`);
}
