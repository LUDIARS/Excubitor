/**
 * リモート MCP の起動口 (catalog の `excubitor-remote-mcp`、Ex が起動する)。
 *
 * loopback (127.0.0.1) にだけ bind する。外からは cloudflared → Ex の公開入口 (public-ingress)
 * → ここ、の経路だけで届く。設定が欠けていれば起動を拒否する。
 *
 * @implements SPEC-EX-REMOTE-MCP-DUET
 */

import { resolve } from 'node:path';
import { serve } from '@hono/node-server';

import { createNamedLogger } from '../shared/logger.js';
import { createAccessIdentityVerifier } from './access-identity.js';
import { buildRemoteMcpApp } from './app.js';
import { createAuditLog } from './audit-log.js';
import { loadRemoteMcpConfig } from './config.js';
import { createDownstream } from './downstream.js';
import { TokenStore } from './token-store.js';

const PURGE_INTERVAL_MS = 60 * 60_000;
const logger = createNamedLogger('excubitor.remote-mcp');

function start(): void {
  const config = loadRemoteMcpConfig();
  const store = new TokenStore(resolve(process.cwd(), config.db_path), {
    accessTtlSec: config.access_token_ttl_sec,
    refreshTtlSec: config.refresh_token_ttl_sec,
  });
  const app = buildRemoteMcpApp({
    config,
    store,
    identity: createAccessIdentityVerifier(config),
    downstream: createDownstream(config),
    audit: createAuditLog(),
  });

  const purge = setInterval(() => {
    try {
      store.purgeExpired();
    } catch (err) {
      logger.warn({ err: (err as Error).message }, 'remote-mcp token purge failed');
    }
  }, PURGE_INTERVAL_MS);
  purge.unref();

  const server = serve({ fetch: app.fetch, hostname: '127.0.0.1', port: config.listenPort }, (info) => {
    logger.info({ port: info.port, public_base_url: config.public_base_url }, 'remote-mcp listening on loopback');
  });

  const shutdown = () => {
    clearInterval(purge);
    server.close(() => {
      store.close();
      process.exit(0);
    });
  };
  process.once('SIGINT', shutdown);
  process.once('SIGTERM', shutdown);
}

try {
  start();
} catch (err) {
  logger.fatal({ err: (err as Error).message }, 'remote-mcp failed to start');
  process.exitCode = 1;
}
