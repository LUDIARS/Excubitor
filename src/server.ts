import { writeDiagnostic } from './shared/diagnostic-log.js';
import { installBeforeExitReport } from './shared/before-exit-report.js';
import { runStartupNpmInstallAndAudit } from './startup/npm-install.js';

const port = Number(process.env.EXCUBITOR_PORT ?? 17332);
// excubitor-backend.exe (native, stage 4a) keeps 17332 and relays to Node on this internal loopback port.
// EXCUBITOR_PORT stays the public port for every self URL.
const listenPort = Number(process.env.EXCUBITOR_LISTEN_PORT ?? port);

type Logger = {
  info: (...args: unknown[]) => void;
  warn: (...args: unknown[]) => void;
  error: (...args: unknown[]) => void;
};

type CloseableServer = {
  close: () => void;
  on: (event: string, listener: (...args: unknown[]) => void) => void;
  ref?: () => void;
  requestTimeout?: number;
  headersTimeout?: number;
  keepAliveTimeout?: number;
};

type SocketLike = {
  on: (event: string, listener: () => void) => void;
};

const fallbackLogger: Logger = {
  info: (...args) => console.info('[excubitor.server]', ...args),
  warn: (...args) => console.warn('[excubitor.server]', ...args),
  error: (...args) => console.error('[excubitor.server]', ...args),
};

let logger: Logger = fallbackLogger;
let shutdown: (() => Promise<void>) | null = null;
let closeDbFn: (() => void) | null = null;
let stopping = false;
let activeServer: CloseableServer | null = null;
let connectionLogTimer: NodeJS.Timeout | null = null;
const activeSockets = new Set<SocketLike>();
const processStartedAt = Date.now();
const requestTimeoutMs = readPositiveIntEnv('EXCUBITOR_BACKEND_REQUEST_TIMEOUT_MS', 95_000);
const headersTimeoutMs = readPositiveIntEnv('EXCUBITOR_BACKEND_HEADERS_TIMEOUT_MS', 65_000);
const keepAliveTimeoutMs = readPositiveIntEnv('EXCUBITOR_BACKEND_KEEP_ALIVE_TIMEOUT_MS', 5_000);

// uncaughtException / unhandledRejection のハンドラでは **logger (pino) を使わない**。
//
// pino は sonic-boom 経由で stdout の fd へ非同期に書く。 supervisor は子の stdout を
// ファイル fd に向けているため、 「出力先 fd が壊れる」 種類の障害では logger.error 自体が
// 同じ例外を再生産し、 ハンドラが自分のトリガーを作り続ける無限ループになる。
//
// 実害 (2026-07-26): `EBADF: bad file descriptor, write` → uncaughtException →
// logger.error → EBADF … のループで logs/excubitor-diagnostic.log が 25 日で 32.4 GB
// (毎秒 165 KB) に達し、 同期書き込みが単一スレッドの CPU を 87% 占有していた。
//
// 記録は writeDiagnostic が担う (同期 fs、 pino 非依存、 同一事象の連投は自前で抑制)。
process.on('uncaughtException', (err) => {
  writeDiagnostic('uncaughtException', { err: err.stack ?? err.message });
});

process.on('unhandledRejection', (reason) => {
  const err = reason instanceof Error ? reason.stack ?? reason.message : String(reason);
  writeDiagnostic('unhandledRejection', { err });
});

// 1 回だけ記録する。 記録の非同期書き込みが次の beforeExit を呼び、無限に繰り返していた (before-exit-report.ts)。
installBeforeExitReport(process, (code) => {
  logger.warn({ code }, 'process beforeExit');
  writeDiagnostic('process.beforeExit', { code });
});

process.on('exit', (code) => {
  writeDiagnostic('process.exit', { code });
});

try {
  const startupNpmStartedAt = Date.now();
  const startupNpm = await runStartupNpmInstallAndAudit(process.cwd());
  writeDiagnostic('server.startup.npm.complete', {
    duration_ms: Date.now() - startupNpmStartedAt,
    install_ok: startupNpm.installOk,
    audit_ok: startupNpm.auditOk,
    issues: startupNpm.issues.length,
    skipped: startupNpm.skipped === true,
  });
  const [
    serverModule,
    observabilityModule,
    dbModule,
    loggerModule,
  ] = await Promise.all([
    import('@hono/node-server'),
    import('./index.js'),
    import('./db/index.js'),
    import('./shared/logger.js'),
  ]);
  const { serve } = serverModule;
  const { bootObservability, recordStartupNpmIssues } = observabilityModule;
  const { openDb, closeDb } = dbModule;
  const { createNamedLogger } = loggerModule;
  closeDbFn = closeDb;
  logger = createNamedLogger('excubitor.server');

  logger.info({ port, argv: process.argv.slice(2), cwd: process.cwd() }, 'starting Excubitor server');
  writeDiagnostic('server.starting', { port, argv: process.argv.slice(2), cwd: process.cwd() });
  openDb('data/excubitor.sqlite');
  writeDiagnostic('server.db.opened');
  recordStartupNpmIssues(startupNpm.issues);

  const booted = await bootObservability();
  shutdown = booted.shutdown;
  writeDiagnostic('server.boot.complete', { duration_ms: Date.now() - processStartedAt });
  booted.router.onError((err, c) => {
    logger.error(
      { err: err.stack ?? err.message, method: c.req.method, path: c.req.path },
      'request failed',
    );
    writeDiagnostic('server.request.failed', {
      err: err.stack ?? err.message,
      method: c.req.method,
      path: c.req.path,
    });
    return c.json({ error: 'internal_server_error', message: err.message }, 500);
  });

  const server = serve({ fetch: booted.router.fetch, port: listenPort, hostname: '127.0.0.1' }) as CloseableServer;
  activeServer = server;
  server.ref?.();
  server.requestTimeout = requestTimeoutMs;
  server.headersTimeout = headersTimeoutMs;
  server.keepAliveTimeout = keepAliveTimeoutMs;
  server.on('connection', (socket: unknown) => {
    const tracked = socket as SocketLike;
    activeSockets.add(tracked);
    tracked.on('close', () => activeSockets.delete(tracked));
  });
  connectionLogTimer = setInterval(() => {
    const payload = {
      active_sockets: activeSockets.size,
      request_timeout_ms: requestTimeoutMs,
      headers_timeout_ms: headersTimeoutMs,
      keep_alive_timeout_ms: keepAliveTimeoutMs,
    };
    logger.info(payload, 'backend connection summary');
    if (activeSockets.size >= 50) writeDiagnostic('server.connections.high', payload);
  }, 30_000);
  connectionLogTimer.unref?.();
  server.on('listening', () => {
    logger.info({ port, requestTimeoutMs, headersTimeoutMs, keepAliveTimeoutMs }, 'Excubitor server listening');
    writeDiagnostic('server.listening', { port, requestTimeoutMs, headersTimeoutMs, keepAliveTimeoutMs });
  });
  server.on('error', (err) => {
    const error = err instanceof Error ? err.stack ?? err.message : String(err);
    const code = (err as NodeJS.ErrnoException).code ?? null;
    logger.error({ err: error, code, port }, 'Excubitor server listen error');
    writeDiagnostic('server.listen.error', { err: error, code, port });
    if (code === 'EADDRINUSE') {
      void shutdownAndExit(1, 'listen address already in use');
    }
  });
  server.on('close', () => {
    logger.warn({ port }, 'Excubitor server closed');
    writeDiagnostic('server.closed', { port });
  });
} catch (err) {
  const error = err instanceof Error ? err.stack ?? err.message : String(err);
  logger.error({ err: error }, 'Excubitor boot failed');
  writeDiagnostic('server.boot.failed', { err: error });
  try { closeDbFn?.(); } catch { /* noop */ }
  process.exitCode = 1;
}

async function shutdownAndExit(exitCode: number, reason: string): Promise<void> {
  if (stopping) return;
  stopping = true;
  logger.info({ reason, exitCode }, 'stopping Excubitor server');
  writeDiagnostic('server.stopping', { reason, exitCode });
  await shutdown?.();
  activeServer?.close();
  if (connectionLogTimer) clearInterval(connectionLogTimer);
  activeSockets.clear();
  try { closeDbFn?.(); } catch (err) {
    logger.warn({ err: (err as Error).message }, 'closeDb failed');
  }
  process.exit(exitCode);
}

const stop = async () => shutdownAndExit(0, 'signal');

process.on('SIGINT', () => { void stop(); });
process.on('SIGTERM', () => { void stop(); });

function readPositiveIntEnv(name: string, fallback: number): number {
  const value = Number(process.env[name]);
  return Number.isFinite(value) && value > 0 ? Math.floor(value) : fallback;
}
