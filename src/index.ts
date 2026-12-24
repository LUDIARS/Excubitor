import { startOverviewCache } from './overview/cache.js';
import { startFederationPayloadCache } from './federation/payload-cache.js';
/**
 * Observability layer の bootstrap + router.
 *
 * Excubitor から雁E��E(2026-05-17). Concordia の startBackend() から `bootObservability()`
 * を呼ぶと:
 *   - catalog 読み込み + DB 同期
 *   - default error rules seed
 *   - process bridge (spawn 子�Eロセスの stdout めElog bus へ流す)
 *   - error detector (log bus を購読してパターン検知 ↁEerror_tasks 投�E)
 *   - scanner loop (docker / git / package version の周期スキャン)
 *   - service-owned catalog / runtime config watcher
 *   - autostart 実衁E
 *   - HTTP router を返す (app.ts でマウンチE
 */

import { Hono } from 'hono';
import { serveStatic } from '@hono/node-server/serve-static';
import { sql as drizzleSql } from 'drizzle-orm';
import { randomUUID } from 'node:crypto';
import { existsSync } from 'node:fs';
import { hostname } from 'node:os';
import { createNamedLogger } from './shared/logger.js';
import { z } from 'zod';

import { db } from './db/client.js';
import { currentDb } from './db/index.js';
import { loadCatalog, type Catalog, type Service } from './catalog/loader.js';
import { syncCatalog } from './catalog/sync.js';
import * as catalogWatcher from './catalog/watcher.js';
import { watchRuntimeConfig, type CatalogWatcherHandle } from './catalog/watcher.js';
import { startScannerLoop } from './scanner/loop.js';
import { syncDockerInstances } from './scanner/sync.js';
import {
  controlServiceViaLocalTool,
  emergencyServiceViaLocalTool,
  localControlStatus,
} from './local-control/service-adapter.js';
import { requestLocalControl } from './local-control/client.js';
import { startFileTail, type FileTailHandle } from './log/file-tail.js';
import { startErrorDetector, setCatalogProvider } from './log/error-detector.js';
import { seedDefaultRules } from './auto_fix/seed.js';
import { CheckoutDirtyError, endInterruptedRuns, runAutoFix } from './auto_fix/runner.js';
import { runInvestigation } from './auto_fix/investigate.js';
import { startSnoozeLoop } from './log/snooze.js';
import { startConcordiaDispatchLoop } from './auto_fix/concordia-dispatch-loop.js';
import { buildReviewsRouter } from './reviews/router.js';
import { buildHubRouter } from './hub/router.js';
import { startViewerManifestPublisher } from './viewer/manifest-publisher.js';
import { monitorSnapshotSchema } from './viewer/monitor-snapshot.js';
import { readCorpusPrefs } from './launch/corpus-prefs.js';
import { buildLaunchRouter, readProjectView } from './launch/router.js';
import { buildConfigRouter } from './secrets/router.js';
import { buildSecretAgentRouter } from './secrets/agent-router.js';
import { buildVaultRouter } from './vault/vault-router.js';
import { buildLocalPostgresRouter } from './local-postgres/router.js';
import { LocalPostgresSetup } from './local-postgres/setup.js';
import { PG_LOCAL_CODE } from './local-postgres/paths.js';
import { buildGarnetAppRouter } from './garnet-app/router.js';
import { GarnetAppSetup } from './garnet-app/setup.js';
import { GARNET_APP_CODE } from './garnet-app/paths.js';
import { buildTestClustersRouter } from './test-clusters/router.js';
import { TestClustersSetup } from './test-clusters/setup.js';
import { PgBackupAdmin } from './pg-backup/admin.js';
import { PG_BACKUP_CODE } from './pg-backup/paths.js';
import { buildPgBackupRouter } from './pg-backup/router.js';
import { startPeriodicTask } from './shared/periodic.js';
import { VAULT_VISIBILITY_PATH, vaultVisibilityOriginGuard } from './vault/vault-visibility-origin.js';
import { buildSecurityReportsRouter } from './security-reports/router.js';
import { localBrowserGuard } from './security/local-browser-guard.js';
import { readBrowserAllowlist } from './security/browser-allowlist-env.js';
import { createAdminAccessVerifier, readAdminAccessConfig } from './security/admin-access.js';
import { describeMeshAuth } from './federation/security/legacy-monitor.js';
import { readMeshAuthPolicy } from './federation/security/legacy-monitor-store.js';
import { buildTerminalRouter } from './terminal/router.js';
import { sharedVault } from './vault/vault.js';
import { getOrCreateAgentToken, agentTokenPath } from './secrets/agent-token.js';
import { legacyTokenAccepted, LEGACY_TOKEN_ENV } from './secrets/secret-agent-auth.js';
import { getOrCreateMeshToken, meshTokenPath } from './federation/mesh-token.js';
import { resealLegacyPeerSecrets } from './federation/store.js';
import { detectSafeMode, detectServiceMode, setSafeMode, isSafeMode, detectLogSafeMode, setLogSafeMode, isLogSafeMode } from './safe-mode.js';
import { setTopologyFromCatalog, getTopologyEnv } from './process/topology.js';
import { setGlobalEnv } from './process/inject.js';
import { setCatalogServices } from './process/service-registry.js';
import { buildUpdateRouter } from './update/router.js';
import { buildDiscoveryRouter } from './discovery/router.js';
import { buildLogStreamRouter } from './log/sse.js';
import { buildLogQueryRouter } from './log/query-router.js';
import { configureLogRingBuffer, recentServiceLogLines } from './log/ring-buffer.js';
import { startParquetCompactionLoop } from './log/parquet-compactor.js';
import { buildPortsRouter } from './scanner/ports-router.js';
import { createPortReportProvider, type PortReportProvider } from './scanner/port-report-cache.js';
import { classifyPortOwnership, type PortOwnership } from './process/port-ownership.js';
import { listenersForService } from './scanner/tailscale-serve.js';
import { servicePortView } from './scanner/service-port-view.js';
import { syncHealthyServiceStates } from './scanner/health-state.js';
import { reconcileStatus } from './scanner/version-reconcile.js';
import type { DowntimeSummary } from './scanner/downtime.js';
import { DowntimeWorkerClient } from './scanner/downtime-worker-client.js';
import {
  readDowntimeSummariesInProcess,
  type DowntimeSummaryReader,
} from './scanner/downtime-reader.js';
import { buildReleaseRouter } from './release/router.js';
import { startMemoryLoop } from './memory/loop.js';
import { buildMemoryRouter } from './memory/router.js';
import { publishResourceAlerts } from './memory/resource-alerts.js';
import { startNetwatch } from './netwatch/runtime.js';
import { loadRunningInstances } from './memory/collector.js';
import { buildNetwatchRouter } from './netwatch/router.js';
import { startNetwatchBlocking } from './netwatch/block-runtime.js';
import { buildBlockRouter } from './netwatch/block-router.js';
import { startDnsFilter } from './dnsfilter/runtime.js';
import { buildDnsFilterRouter } from './dnsfilter/router.js';
import { startProcessSnapshotLoop } from './process-snapshot/loop.js';
import { publishProcessSnapshot, type ProcessSnapshot } from './process-snapshot/store.js';
import { publishHealthResults } from './scanner/health-cache.js';
import type { ServiceHealthResult } from './scanner/health.js';
import { buildProcessSnapshotRouter } from './process-snapshot/router.js';
import { buildFederationRouter } from './federation/router.js';
import { buildDailyUpdateRouter } from './update/daily/router.js';
import { buildFederationPublicRouter } from './federation/public-router.js';
import { createColabRuntime } from './colab/runtime.js';
import {
  startFederationListener,
  type FederationListenerHandle,
  type FederationListenerStatus,
} from './federation/listener.js';
import { startPeerPoller } from './federation/peer-poller.js';
import { createOperationRunner } from './federation/operations/runner.js';
import { selfRepoOf } from './federation/operations/self-operation.js';
import { captureSelfVersion } from './federation/self-version.js';
import { buildCfTunnelRouter } from './cf-tunnel/router.js';
import { startIntrusionRuntime } from './intrusion/runtime.js';
import { buildCfAccessRouter } from './cf-tunnel/access-router.js';
import { buildCfAccessPolicyRouter } from './cf-tunnel/access-policy-router.js';
import { buildCfAccessTokenHeaderRouter } from './cf-tunnel/access-token-header-router.js';
import { buildCfRemovalRouter } from './cf-tunnel/removal-router.js';
import { nativeOwns, nativeTokenMatches } from './shared/native-owned.js';
import { startRetentionLoop } from './db/retention.js';
import { startProcessLogTail, type ProcessLogTailHandle } from './log/process-log-tail.js';
import { arsRoot } from './shared/roots.js';
import { reconcileMcpJson, shouldReconcileMcpJson, DEFAULT_BACKEND_PORT } from './mcp/mcp-json.js';
import { buildMcpHttpRouter } from './mcp/http.js';
import { createAwsComputeRuntime } from './aws-compute/runtime.js';
import { writeDiagnostic } from './shared/diagnostic-log.js';
import { resolveBuildVersion, type BuildVersionInfo } from './shared/build-version.js';
import { acquireRedisLock, redisCacheKey, writeRedisJson } from './shared/redis-cache.js';
import type { StartupNpmIssue } from './startup/npm-install.js';
import { SERVICE_VERSION_ENV, selfReportedVersion } from './process/service-version.js';
import { configureEngineEndpoint, describeEndpoint, resolveEngineEndpoint } from './docker/engine-endpoint.js';

const logger = createNamedLogger('concordia.observability');
const httpLogger = createNamedLogger('excubitor.http');
const observabilityStartedAt = new Date().toISOString();

/** backend 自身の listen port (server.ts と同じ導出)。 MCP の self-URL 等に使う。 */
function backendPort(): number {
  const n = Number(process.env.EXCUBITOR_PORT);
  return Number.isFinite(n) && n > 0 ? Math.floor(n) : DEFAULT_BACKEND_PORT;
}

const SLOW_REQUEST_MS = readPositiveIntEnv('EXCUBITOR_SLOW_REQUEST_MS', 5_000);
const HUNG_REQUEST_MS = readPositiveIntEnv('EXCUBITOR_HUNG_REQUEST_MS', 60_000);
const BUILD_VERSION_CACHE_MS = readPositiveIntEnv('EXCUBITOR_BUILD_VERSION_CACHE_MS', 60_000);
const BUILD_VERSION_REDIS_TTL_MS = cacheStorageTtl(BUILD_VERSION_CACHE_MS);
const FUNCTION_METRICS_TIMEOUT_MS = readPositiveIntEnv('EXCUBITOR_FUNCTION_METRICS_TIMEOUT_MS', 10_000);

const ControlBodySchema = z.object({
  action: z.enum(['start', 'stop', 'restart']),
  /** never: 呼び出し元がこの checkout をもうビルドした。stop では使わない。 */
  build: z.enum(['auto', 'never']).optional(),
});

const ExcubitorControlBodySchema = z.object({
  action: z.enum(['start', 'stop', 'restart']),
});

const EmergencyBodySchema = z.object({
  action: z.enum(['kill-port', 'claude-port-fix']),
  prompt: z.string().max(4000).optional(),
  port: z.number().int().optional(),
});

interface ObservabilityHandle {
  router: Hono;
  shutdown: () => Promise<void>;
}

export interface BootObservabilityOptions {
  /** Test/embedded override. File-backed production DBs use a worker by default. */
  readDowntimeSummaries?: DowntimeSummaryReader;
}

let currentCatalog: Catalog | null = null;
let buildVersionCache: { key: string; value: BuildVersionInfo | null; capturedAt: number } | null = null;
let buildVersionPending: Promise<void> | null = null;

function findService(code: string): Service | undefined {
  return currentCatalog?.services.find((s) => s.code === code);
}

function serviceFunctionMetricBaseUrl(svc: Service): string | null {
  const port = serviceFunctionMetricPort(svc);
  return port == null ? null : `http://127.0.0.1:${port}`;
}

function serviceFunctionMetricPort(svc: Service): number | null {
  if (typeof svc.backend_port === 'number') return svc.backend_port;
  const rolePort = svc.ports?.find((p) => ['backend', 'api', 'service'].includes(p.role))?.port;
  if (typeof rolePort === 'number') return rolePort;
  if (typeof svc.port === 'number') return svc.port;
  if (typeof svc.frontend_port === 'number') return svc.frontend_port;
  const firstPort = svc.ports?.[0]?.port;
  return typeof firstPort === 'number' ? firstPort : null;
}

function copyFunctionMetricQuery(target: URL, source: URLSearchParams): void {
  for (const key of ['limit', 'kind', 'domain', 'sort', 'service']) {
    const value = source.get(key);
    if (value) target.searchParams.set(key, value);
  }
}

async function readUpstreamJsonOrText(res: Response): Promise<unknown> {
  const text = await res.text();
  if (!text) return null;
  try {
    return JSON.parse(text) as unknown;
  } catch {
    return truncate(text, 4000);
  }
}

function upstreamErrorMessage(body: unknown): string | null {
  if (!body || typeof body !== 'object') return typeof body === 'string' ? body : null;
  const record = body as Record<string, unknown>;
  const message = record.message ?? record.error;
  return typeof message === 'string' ? message : null;
}

async function cachedBuildVersion(): Promise<BuildVersionInfo | null> {
  if (!currentCatalog) return null;
  const now = Date.now();
  const key = buildVersionCacheKey(currentCatalog);
  if (buildVersionCache?.key === key) {
    if (now - buildVersionCache.capturedAt >= BUILD_VERSION_CACHE_MS) refreshBuildVersion(currentCatalog);
    return buildVersionCache.value;
  }
  buildVersionCache = { key, value: null, capturedAt: now };
  refreshBuildVersion(currentCatalog);
  return buildVersionCache.value;
}

function refreshBuildVersion(catalog: Catalog): void {
  if (buildVersionPending) return;
  buildVersionPending = (async () => {
      const key = buildVersionCacheKey(catalog);
      const lock = await acquireRedisLock(`${key}:refresh`, Math.max(BUILD_VERSION_CACHE_MS, 1_000));
      if (lock === false) return;
      const value = await resolveBuildVersion(catalog, 'excubitor', process.cwd());
      if (currentCatalog === catalog) {
        const entry = { value, capturedAt: Date.now() };
        buildVersionCache = { key, ...entry };
        if (lock === true) await writeRedisJson(key, entry, BUILD_VERSION_REDIS_TTL_MS);
      }
    })()
    .catch((err: unknown) => {
      const message = err instanceof Error ? err.message : String(err);
      logger.warn({ err: message }, 'build version refresh failed');
      writeDiagnostic('buildVersion.refresh.failed', { err: message });
    })
    .finally(() => {
      buildVersionPending = null;
    });
}

function buildVersionCacheKey(catalog: Catalog): string {
  const base = catalog.project_versions.excubitor;
  return redisCacheKey(`build-version:v1:${base?.major ?? 'none'}:${base?.minor ?? 'none'}`);
}

/**
 * Excubitor is a service too. Publish its resolved build identity through the
 * same runtime contract used for supervised child services before the HTTP UI
 * begins serving requests.
 *
 * @implements SPEC-SERVICE-RUNTIME-VERSION
 */
async function publishExcubitorRuntimeVersion(catalog: Catalog): Promise<void> {
  const build = await resolveBuildVersion(catalog, 'excubitor', process.cwd());
  const version = build?.version ?? '0.0.0+unversioned';
  process.env[SERVICE_VERSION_ENV] = version;
  logger.info(
    { version, versionSource: build?.patch_source ?? 'unversioned', gitHash: build?.git_hash ?? null },
    'Excubitor runtime version published',
  );
}

/**
 * catalog の `docker.host` を Engine API クライアントへ反映し、 解決結果をログに残す。
 * 解釈できない値は既定へ落ちるが、 黙って別の daemon を監視し続けないよう warn を出す。
 */
function applyEngineEndpoint(configHost: string | undefined): void {
  const { endpoint, invalid } = resolveEngineEndpoint(configHost);
  configureEngineEndpoint(configHost);
  if (invalid) {
    logger.warn(
      { invalid, endpoint: describeEndpoint(endpoint) },
      'unparsable docker host; falling back to default docker engine endpoint',
    );
    return;
  }
  logger.info({ endpoint: describeEndpoint(endpoint) }, 'docker engine endpoint');
}

/**
 * 宣言ポートの占有者を判定する。
 *
 * state と health_ok を並べるだけだと、 2026-08-08 のように「state=crashed なのに
 * health_ok=true」を見た人が「crashed だが生きている」としか読めない。 実際には
 * Excubitor の管理外に落ちた旧プロセスが port を握って応答していた。
 */
async function portOwnershipByCode(
  provider: PortReportProvider,
  records: ReadonlyArray<Record<string, unknown>>,
): Promise<Map<string, PortOwnership>> {
  const snapshot = await provider.snapshot();
  const listeners = snapshot.report.listeners;
  const localHostname = hostname();
  const byCode = new Map<string, PortOwnership>();
  for (const r of records) {
    const code = String(r.code ?? '');
    if (!code) continue;
    const host = r.host_hostname == null ? null : String(r.host_hostname);
    const persistedPid = typeof r.pid === 'number' && Number.isSafeInteger(r.pid) && r.pid > 0
      ? r.pid
      : undefined;
    byCode.set(code, classifyPortOwnership({
      port: servicePortView(r).port,
      // Lifecycle は別プロセスの local-control supervisor が所有する。backend 内の
      // process manager ではなく、supervisor が service_instances に永続化した PID を使う。
      managedPid: persistedPid,
      // tailscale serve の特例サービスでは tailscaled の転送用待ち受けを「管理外の占有」と出さない。
      listeners: listenersForService(r.catalog_snapshot, listeners),
      healthOk: r.health_ok === null || r.health_ok === undefined ? null : Boolean(r.health_ok),
      // ローカルのリスナー一覧は remote host / docker のサービスについて何も言えない。
      // 起動直後の fallback も空の実測ではないため、free と断定しない。
      local: snapshot.listenersObserved
        && r.docker_id == null
        && (host === null || host.toLowerCase() === localHostname.toLowerCase()),
    }));
  }
  return byCode;
}

function serviceRowView(
  r: Record<string, unknown>,
  downtime: DowntimeSummary | null = null,
  ownership: PortOwnership | null = null,
): Record<string, unknown> {
  const health = parseHealthDetail(r.health_detail_raw);
  return {
    id: r.id,
    code: r.code,
    name: r.name,
    catalog_snapshot: typeof r.catalog_snapshot === 'string'
      ? JSON.parse(r.catalog_snapshot)
      : r.catalog_snapshot,
    state: r.state ?? 'unknown',
    docker_id: r.docker_id ?? null,
    last_seen_at: r.last_seen_at ?? null,
    git_branch: r.git_branch ?? null,
    git_hash: r.git_hash ?? null,
    git_dirty: r.git_dirty ?? null,
    package_version: r.package_version ?? null,
    // 版の突き合わせ (scanner/version-reconcile.ts)。 mismatch は
    // 「起動後にディスクが進んだ」 = 再起動しないと反映されない状態を指す。
    disk_version: r.disk_version ?? null,
    reported_version: r.reported_version ?? null,
    version_reconcile: reconcileStatus(
      r.disk_version as string | null,
      r.reported_version as string | null,
    ),
    ...servicePortView(r),
    host: r.host_hostname ? { hostname: r.host_hostname, name: r.host_name } : null,
    health_ok: r.health_ok === null || r.health_ok === undefined ? null : Boolean(r.health_ok),
    health_reason: health.reason,
    health_detail: health.detail,
    health_checked_at: r.health_checked_at ?? null,
    // 宣言ポートを誰が握っているか。 health_ok をそのまま健全と読んでよいかは
    // health_trusted で示す (false なら port_owner_reason に理由が入る)。
    port_owner: ownership?.owner ?? 'unknown',
    port_holder_pids: ownership?.holderPids ?? [],
    health_trusted: ownership?.healthTrusted ?? true,
    port_owner_reason: ownership?.reason ?? null,
    downtime_24h: downtime,
    updated_at: r.updated_at,
  };
}

function installRequestLogging(app: Hono): void {
  app.use('*', async (c, next) => {
    const startedAt = Date.now();
    const requestId = c.req.header('x-request-id')
      ?? c.req.header('x-correlation-id')
      ?? randomUUID();
    const url = new URL(c.req.url);
    const streaming = (c.req.header('accept') ?? '').toLowerCase().includes('text/event-stream');
    const base = {
      request_id: requestId,
      method: c.req.method,
      path: url.pathname,
      query: redactedQuery(url.searchParams),
      user_agent: c.req.header('user-agent') ?? null,
      cf_ray: c.req.header('cf-ray') ?? null,
      forwarded_for: c.req.header('cf-connecting-ip') ?? c.req.header('x-forwarded-for') ?? null,
      streaming,
    };
    c.header('x-excubitor-request-id', requestId);
    httpLogger.info(base, 'request start');

    let error: unknown = null;
    const slowTimer = streaming ? null : setTimeout(() => {
      const payload = { ...base, duration_ms: Date.now() - startedAt };
      httpLogger.warn(payload, 'request still running');
      writeDiagnostic('http.request.slow', payload);
    }, SLOW_REQUEST_MS);
    const hungTimer = streaming ? null : setTimeout(() => {
      const payload = { ...base, duration_ms: Date.now() - startedAt };
      httpLogger.error(payload, 'request hung');
      writeDiagnostic('http.request.hung', payload);
    }, HUNG_REQUEST_MS);
    slowTimer?.unref?.();
    hungTimer?.unref?.();

    try {
      await next();
    } catch (err) {
      error = err;
      throw err;
    } finally {
      if (slowTimer) clearTimeout(slowTimer);
      if (hungTimer) clearTimeout(hungTimer);
      const duration = Date.now() - startedAt;
      const status = c.res.status;
      const payload = {
        ...base,
        status,
        duration_ms: duration,
        error: error instanceof Error ? error.stack ?? error.message : error ? String(error) : null,
      };
      if (error) {
        httpLogger.error(payload, 'request failed');
        writeDiagnostic('http.request.failed', payload);
      } else if (!streaming && duration >= SLOW_REQUEST_MS) {
        httpLogger.warn(payload, 'request complete slow');
        writeDiagnostic('http.request.complete.slow', payload);
      } else if (status >= 500) {
        httpLogger.warn(payload, 'request complete error status');
        writeDiagnostic('http.request.complete.error', payload);
      } else {
        httpLogger.info(payload, 'request complete');
      }
    }
  });
}

function redactedQuery(params: URLSearchParams): Record<string, string> | null {
  if ([...params.keys()].length === 0) return null;
  const out: Record<string, string> = {};
  for (const [key, value] of params.entries()) {
    out[key] = /token|secret|password|key|auth/i.test(key) ? '[redacted]' : truncate(value, 200);
  }
  return out;
}

function truncate(value: string, max: number): string {
  return value.length > max ? `${value.slice(0, max)}...` : value;
}

function readPositiveIntEnv(name: string, fallback: number): number {
  const value = Number(process.env[name]);
  return Number.isFinite(value) && value > 0 ? Math.floor(value) : fallback;
}

function cacheStorageTtl(freshMs: number): number {
  return Math.max(freshMs * 12, 60_000);
}

function parseHealthDetail(raw: unknown): { reason: string | null; detail: string | null } {
  if (raw === null || raw === undefined) return { reason: null, detail: null };
  try {
    const value = typeof raw === 'string' ? JSON.parse(raw) : raw;
    if (value && typeof value === 'object') {
      const record = value as Record<string, unknown>;
      return {
        reason: typeof record.reason === 'string' ? record.reason : null,
        detail: typeof record.detail === 'string' ? record.detail : null,
      };
    }
  } catch {
    return { reason: null, detail: String(raw) };
  }
  return { reason: null, detail: String(raw) };
}

export function recordStartupNpmIssues(issues: StartupNpmIssue[]): void {
  for (const issue of issues) {
    const existing = db().get(drizzleSql`
      SELECT id, occurrence_count FROM error_tasks
      WHERE service_instance_id IS NULL
        AND summary = ${issue.summary}
        AND state IN ('open', 'ack')
      LIMIT 1
    `) as { id: string; occurrence_count: number } | undefined;
    if (existing) {
      db().run(drizzleSql`
        UPDATE error_tasks
        SET occurrence_count = ${Number(existing.occurrence_count ?? 1) + 1},
            log_excerpt = ${issue.detail},
            last_seen_at = unixepoch() * 1000,
            updated_at = unixepoch() * 1000
        WHERE id = ${existing.id}
      `);
      continue;
    }
    db().run(drizzleSql`
      INSERT INTO error_tasks (id, severity, summary, log_excerpt, first_seen_at, last_seen_at)
      VALUES (${randomUUID()}, 'error', ${issue.summary}, ${issue.detail}, unixepoch() * 1000, unixepoch() * 1000)
    `);
  }
}

/** LogSafeMode 用の no-op handle 本体 (shutdown / reload 経路を通常起動と同形に保つ)。 */
const logSafeModeNoop = (): void => { /* log safe mode: nothing started */ };
const logSafeModeAsyncNoop = async (): Promise<void> => { /* log safe mode: nothing started */ };

/** @implements SPEC-SERVICE-RUNTIME-VERSION */
export async function bootObservability(options: BootObservabilityOptions = {}): Promise<ObservabilityHandle> {
  // Determine log safe mode before startup begins so logging subsystems can
  // observe it during their own initialization.
  const logSafeMode = detectLogSafeMode();
  setLogSafeMode(logSafeMode);
  // secret-agent: 旧共有トークンを用意 (無ければ生成)。 Ex が起動するサービスにはサービスごとの token を
  // env で渡す (process/inject.ts)。 旧共有 token は移行期間だけ受ける (secret-agent-auth.ts)。
  getOrCreateAgentToken();
  logger.info({ tokenPath: agentTokenPath(), legacyAccepted: legacyTokenAccepted() }, 'secret-agent token ready');
  if (legacyTokenAccepted()) {
    logger.warn(`secret-agent still accepts the legacy shared token; set ${LEGACY_TOKEN_ENV}=reject after callers use service tokens`);
  }
  // 拠点間 token は secret-agent と分ける (初回は旧共有 token の値で作り、 既存のピア登録を保つ)。
  getOrCreateMeshToken();
  logger.info({ tokenPath: meshTokenPath() }, 'federation mesh token ready');

  // .mcp.json (ワークスペース直下) の excubitor エントリを backend 直載せの
  // Streamable HTTP (`/mcp`) に整合する。 旧 stdio 形式 (セッション毎プロセス) からの
  // 移行もここで自動的に行われる。 自分の MCP なので Excubitor が own。
  //
  // ただし共有 `.mcp.json` を書き換えてよいのは「通常起動」 (SafeMode でない + 既定ポート)
  // のときだけ。 scratch 起動・別ポート起動・SafeMode 起動は一時的/非常用の起動なので、
  // 常用 Excubitor の正規 `.mcp.json` を今回の (非常用) port に書き換えて壊さないよう
  // reconcile をスキップし、 スキップした事実をログに残す (無言で挙動を変えない)。
  // C++ の exe が /mcp を持つときは exe が自分で整合する (段6a)。
  const mcpPort = backendPort();
  const mcpGate = shouldReconcileMcpJson({ safeMode: detectSafeMode(), port: mcpPort });
  if (nativeOwns('mcp')) {
    logger.info('.mcp.json is kept by the native backend');
  } else if (mcpGate.reconcile) {
    try {
      const r = reconcileMcpJson(arsRoot(), mcpPort);
      if (r.changed) logger.info({ path: r.path, reason: r.reason }, '.mcp.json reconciled');
    } catch (err) {
      logger.warn({ err: (err as Error).message }, '.mcp.json reconcile failed (継続)');
    }
  } else {
    logger.info(
      { port: mcpPort, defaultPort: DEFAULT_BACKEND_PORT, reason: mcpGate.skipReason },
      '.mcp.json reconcile skipped (非通常起動: 共有 MCP 設定を保護)',
    );
  }

  // boot: catalog ↁEDB sync
  currentCatalog = loadCatalog();
  applyEngineEndpoint(currentCatalog.docker?.host);
  configureLogRingBuffer({
    perService: currentCatalog.log_store.ring_lines_per_service,
    global: currentCatalog.log_store.ring_lines_global,
  });
  await publishExcubitorRuntimeVersion(currentCatalog);
  refreshBuildVersion(currentCatalog);
  const sync = await syncCatalog(currentCatalog);
  logger.info(
    { upserted: sync.upserted, deactivated: sync.deactivated, total: currentCatalog.services.length },
    'catalog synced',
  );
  // Beside the C++ backend the runs are its own, and one may be under way.
  const interruptedRuns = nativeOwns('auto-fix') ? 0 : endInterruptedRuns();
  if (interruptedRuns > 0) logger.warn({ count: interruptedRuns }, 'auto-fix runs left by an earlier process were ended');

  // catalog から topology env (URL/port) を構築。 spawn 時に全サービスへ注入する。
  setTopologyFromCatalog(currentCatalog);
  setCatalogServices(currentCatalog.services);
  setGlobalEnv(currentCatalog.global?.env ?? {});

  // Lifecycle ownership and PID reconciliation live in the local supervisor.
  // This process only mirrors observed health into the monitoring database.
  // excubitor-backend.exe (段5b) が監視を受け持つときは、結果を内部ポートで受け取るだけ。
  const nativeMonitor = nativeOwns('monitor');
  if (!nativeMonitor) await syncHealthyServiceStates(currentCatalog);

  // exe (段5d) がログを受け持つときは、購読/集積系もログの窓口も Node では動かさない。
  const nativeLogs = nativeOwns('logs');
  const nodeLogs = !logSafeMode && !nativeLogs;
  if (!nativeLogs) await seedDefaultRules();
  // LogSafeMode: ログ購読/集積系を丸ごと起動しない (詳細は safe-mode.ts)。
  // handle は no-op スタブにして shutdown / reloadCatalog の経路は変えない。
  if (logSafeMode) {
    logger.warn('LOG SAFE MODE: file-tail / process-log-tail / error-detector / parquet compaction disabled');
  }
  const fileTailHandle: FileTailHandle = nodeLogs
    ? startFileTail(currentCatalog)
    : { stop: logSafeModeNoop, refresh: logSafeModeNoop };
  const processLogTailHandle: ProcessLogTailHandle = nodeLogs
    ? await startProcessLogTail(currentCatalog)
    : { refresh: logSafeModeAsyncNoop, stop: logSafeModeAsyncNoop };
  setCatalogProvider(() => currentCatalog!);
  const errorDetectorHandle = nodeLogs
    ? await startErrorDetector()
    : { stop: logSafeModeNoop };
  // 段6c: Anatomia のクラッシュを Concordia へ頼むのは exe が持つ。
  const snoozeHandle = nativeLogs ? undefined : startSnoozeLoop();
  const dispatchHandle = nativeOwns('auto-fix') ? { stop: () => {} } : startConcordiaDispatchLoop(() => currentCatalog!);
  // 死活確認 (短周期) と棚卸し (長周期) の 2 本。 catalog は live 参照で reload に追随させる。
  const scannerHandle = nativeMonitor ? { stop: () => {} } : startScannerLoop(() => currentCatalog!);
  // WMI/ps の全プロセス走査はこの loop だけが担当し、memory/Concordia はキャッシュを参照する。
  const processSnapshotHandle = nativeMonitor ? { stop: () => {} } : startProcessSnapshotLoop();
  // メモリ監視ループ (プロセス RSS / docker stats / WSL → 時系列 + leak 検知)。
  // catalog は live 参照で渡し、 file watch 後の memory_monitor 設定変更にも追従させる。
  const nativeMemory = nativeOwns('memory');
  const memoryHandle = nativeMemory ? { stop: () => {} } : startMemoryLoop(() => currentCatalog!);
  // 通信監視 (tshark で通信先を集め国外をマーク、 Tela 用一覧を書き出す)。 env
  // EXCUBITOR_NETWATCH_INTERFACE を設定した拠点だけ tshark を起動する。 spec/feature/network-watch.md
  // 段5h: 通信監視・遮断・DNS フィルタ・Cloudflare の窓口・公開用の入口・セキュリティ報告は exe が持つ。
  const nativeGuards = nativeOwns('guards');
  const netwatchHandle = nativeGuards ? null : startNetwatch({
    getCatalog: () => currentCatalog!,
    // サービス (とその子孫) の通信を一覧から外すための根 pid。 起動は supervisor が持つので DB の running instance から引く。
    listServiceRoots: () => [...loadRunningInstances().values()]
      .filter((instance) => instance.pid !== null)
      .map((instance) => ({ code: instance.code, pid: instance.pid! })),
  });
  // 遮断 (Windows ファイアウォール)。 人が API で登録した遮断の希望状態を書き、 管理者権限の同期タスクが反映する。
  const netwatchBlocking = nativeGuards ? null : startNetwatchBlocking({ getCatalog: () => currentCatalog! });
  // DNS フィルタ (中継して規則に当たる名前を NXDOMAIN で止める)。 env EXCUBITOR_DNS_FILTER_LISTEN と
  // EXCUBITOR_DNS_FILTER_UPSTREAM を設定した拠点だけ待ち受ける。 解決した名前は通信監視の名前付けへ渡す。
  // spec/feature/dns-filter.md
  const dnsFilterHandle = nativeGuards ? null : startDnsFilter({
    getCatalog: () => currentCatalog!,
    onAnswer: (answer) => netwatchHandle?.recordDnsAnswer(answer),
  });
  // 構造化された死活履歴の retention 剪定。
  // 旧 master 鍵 (hostname + user) で暗号化された peer secret を KeyStore の鍵で暗号化し直す。
  try {
    const reseal = resealLegacyPeerSecrets();
    if (reseal.resealed > 0 || reseal.failed > 0) logger.info(reseal, 'remote_peers secrets re-encrypted with the stored master key');
  } catch (err) {
    logger.warn({ err: (err as Error).message }, 'remote_peers re-encryption skipped; legacy values kept');
  }
  // excubitor-backend.exe (段5a-1) が掃除を受け持つときは Node では回さない。
  const retentionHandle = nativeOwns('retention')
    ? { stop: () => {} }
    : startRetentionLoop(() => currentCatalog!);
  // 拠点間ヘルス: 有効な各ピアの health (相手がキャッシュしている値) を周期的に取りに行く。
  // 段5g: exe が拠点間リスナー・巡回・概要を持つときは、 ここでは始めない。
  const nativeFederation = nativeOwns('federation');
  const peerPollerHandle = nativeFederation ? { stop: () => {} } : startPeerPoller({ getCatalog: () => currentCatalog! });
  // 拠点への依頼 (更新 / 再起動 / デプロイ / 反映) を 1 件ずつ実行する。 起動時の版を控えてから
  // recover し、 自己再起動をまたいだ依頼の結果 (起動した版が期待どおりか) を確定する。
  const selfVersion = await captureSelfVersion(selfRepoOf(currentCatalog!).dir);
  // 段5g-2: exe が拠点を持つときは、 依頼も exe が受けて実行する。 二重に実行しないよう、 ここでは作らない。
  const operationRunner = nativeFederation ? null : createOperationRunner({ getCatalog: () => currentCatalog! });
  operationRunner?.recover(selfVersion.hash);
  // 拠点間専用リスナー。 EXCUBITOR_FEDERATION_LISTEN を設定した拠点だけ、 Tailscale /
  // Cloudflare Mesh 側のアドレスに bind して他拠点向け API だけを出す (本体 17332 は loopback のまま)。
  // 公開面は 1 つだけ作り、 本体とリスナーで共有する (再送防止の nonce を共有するため)。
  let federationListener: FederationListenerHandle | null = null;
  const getListenerStatus = (): FederationListenerStatus =>
    federationListener?.status() ?? { enabled: false, listening: [], error: null };
  const federationPayloadCache = nativeFederation
    ? { read: () => null, stop: () => {} }
    : startFederationPayloadCache(() => currentCatalog!, getListenerStatus);
  const overviewCache = nativeFederation ? null : startOverviewCache(() => currentCatalog!);
  // 段6e: exe が持つときは、 ここでは作らない。
  const colab = nativeOwns('colab') ? null : createColabRuntime(currentDb(), () => !isSafeMode());
  const federationPublicRouter = operationRunner && buildFederationPublicRouter({
    readHealth: federationPayloadCache.read,
    getCatalog: () => currentCatalog!,
    getListenerStatus,
    runner: operationRunner,
  });
  if (federationPublicRouter) {
    federationListener = startFederationListener({
      publicRouter: federationPublicRouter,
      ...(colab ? { peerOnlyRouter: colab.meshRouter } : {}),
      catalog: currentCatalog!,
    });
  }
  const meshAuth = describeMeshAuth(readMeshAuthPolicy);
  if (meshAuth.warning && !nativeFederation) logger.warn({ mesh_auth: meshAuth }, meshAuth.warning);
  const parquetHandle = nodeLogs
    ? startParquetCompactionLoop(() => currentCatalog!)
    : { stop: logSafeModeNoop };
  const databasePath = currentDb().name;
  const downtimeWorker = options.readDowntimeSummaries || databasePath === ':memory:'
    ? null
    : new DowntimeWorkerClient(databasePath);
  const readDowntimeSummaries = options.readDowntimeSummaries
    ?? downtimeWorker?.read
    ?? readDowntimeSummariesInProcess;
  // service-owned catalogs と Excubitor runtime config を再集積し、各 subsystem へ反映する。
  const reloadCatalog = async (reason: string): Promise<number> => {
    const fresh = loadCatalog();
    const result = await syncCatalog(fresh);
    currentCatalog = fresh;
    applyEngineEndpoint(fresh.docker?.host);
    configureLogRingBuffer({
      perService: fresh.log_store.ring_lines_per_service,
      global: fresh.log_store.ring_lines_global,
    });
    buildVersionCache = null;
    // runtime version は「このプロセスが起動時に読み込んだ版」なので、catalog reload
    // では更新しない。ここでディスク上の新版へ進めると、再起動前の旧プロセスが新版を
    // 名乗り、version reconciliation が偽の match になってしまう。
    refreshBuildVersion(fresh);
    setTopologyFromCatalog(fresh);
    setCatalogServices(fresh.services);
    setGlobalEnv(fresh.global?.env ?? {});
    fileTailHandle.refresh(fresh);
    await processLogTailHandle.refresh(fresh);
    logger.info(
      { upserted: result.upserted, deactivated: result.deactivated, total: fresh.services.length, reason },
      'catalog reloaded',
    );
    return fresh.services.length;
  };
  // excubitor-backend.exe (段5a-2) が catalog のファイルを見ているときは Node では見ない。
  // exe は変化を見つけると内部ポートの /api/v1/internal/native/catalog-reload を呼ぶ。
  const nativeCatalogWatch = nativeOwns('catalog-watch');
  const watcherHandle: CatalogWatcherHandle = nativeCatalogWatch
    ? { stop: () => {} }
    : watchRuntimeConfig('excubitor.config.yaml', async () => {
        await reloadCatalog('runtime config change');
      });
  // Stable root watchers discover new fragment files themselves. Keeping this handle across reloads
  // prevents a reload from cancelling a debounce timer that was scheduled by a concurrent change.
  const fragmentWatcherHandle: CatalogWatcherHandle | null = nativeCatalogWatch ? null : Object.prototype.hasOwnProperty.call(
    catalogWatcher,
    'watchFragments',
  )
    ? catalogWatcher.watchFragments(async () => {
        await reloadCatalog('fragment change');
      })
    : null;
  if (!fragmentWatcherHandle && !nativeCatalogWatch) {
    logger.warn('fragment watcher unavailable; catalog fragments require an explicit reload');
  }
  // The backend never owns service lifecycle. Safe mode remains visible for
  // compatibility, while autostart/launch decisions are made by the supervisor.
  const safeMode = detectSafeMode();
  const serviceMode = detectServiceMode();
  setSafeMode(safeMode);
  logger.info({ safeMode }, 'service lifecycle delegated to local-control supervisor');

  // ─── HTTP router ───────────────────────────────────────
  const app = new Hono();
  // 公開 URL / 拠点 IP からの管理画面は管理者が env で明示した origin だけ許可する (既定は loopback のみ)。
  // 公開ホストは Cloudflare Access の JWT 検証が必須。 Access の設定が無ければ公開ホストを外す (fail-closed)。
  const adminAccessConfig = readAdminAccessConfig();
  const browserAllowlist = readBrowserAllowlist(process.env, adminAccessConfig);
  const adminAccess = adminAccessConfig && browserAllowlist.accessHosts.size > 0 ? createAdminAccessVerifier(adminAccessConfig) : null;
  app.use(VAULT_VISIBILITY_PATH, vaultVisibilityOriginGuard(browserAllowlist));
  app.use('/api/*', localBrowserGuard({ allowlist: browserAllowlist, access: adminAccess }));
  app.use('/mcp', localBrowserGuard({ allowlist: browserAllowlist, access: adminAccess }));
  installRequestLogging(app);

  app.onError((err, c) => {
    logger.error(
      { err: err.stack ?? err.message, method: c.req.method, path: c.req.path },
      'observability request failed',
    );
    writeDiagnostic('observability.request.failed', {
      err: err.stack ?? err.message,
      method: c.req.method,
      path: c.req.path,
    });
    return c.json({ error: 'internal_server_error', message: err.message }, 500);
  });

  // reviews router (path 冁E�Eで /api/v1/reviews を持つ ので root mount)
  app.get('/health', (c) =>
    c.json({
      ok: true,
      service: 'excubitor',
      // 走っているプロセスが読み込んだ版 (AIFormat `RULE_SRE.md` §2)。
      version: selfReportedVersion(),
      pid: process.pid,
      instance_token: process.env.EXCUBITOR_INSTANCE_TOKEN ?? null,
      safe_mode: isSafeMode(),
      log_safe_mode: isLogSafeMode(),
      started_at: observabilityStartedAt,
    }),
  );

  if (nativeCatalogWatch) {
    app.post('/api/v1/internal/native/catalog-reload', async (c) => {
      if (!nativeTokenMatches(c.req.header('x-excubitor-native-token'))) return c.json({ error: 'forbidden' }, 403);
      const services = await reloadCatalog('native catalog change');
      return c.json({ ok: true, services });
    });
  }
  if (nativeMonitor) {
    app.post('/api/v1/internal/native/process-snapshot', async (c) => {
      if (!nativeTokenMatches(c.req.header('x-excubitor-native-token'))) return c.json({ error: 'forbidden' }, 403);
      const body = await c.req.json() as ProcessSnapshot;
      publishProcessSnapshot(body.processes, body.sampledAt);
      return c.json({ ok: true });
    });
    app.post('/api/v1/internal/native/health', async (c) => {
      if (!nativeTokenMatches(c.req.header('x-excubitor-native-token'))) return c.json({ error: 'forbidden' }, 403);
      const body = await c.req.json() as {
        startedAt: number;
        completedAt: number;
        intervalMs: number;
        results: Record<string, ServiceHealthResult>;
      };
      publishHealthResults({ ...body, results: new Map(Object.entries(body.results)) });
      return c.json({ ok: true });
    });
  }

  if (nativeMemory) {
    app.post('/api/v1/internal/native/resource-alerts', async (c) => {
      if (!nativeTokenMatches(c.req.header('x-excubitor-native-token'))) return c.json({ error: 'forbidden' }, 403);
      publishResourceAlerts(await c.req.json() as Parameters<typeof publishResourceAlerts>[0]);
      return c.json({ ok: true });
    });
  }

  app.get('/api/v1/local-control/status', async (c) => {
    try {
      const supervisor = await localControlStatus({ timeoutMs: 1_000 });
      return c.json({ ok: true, supervisor });
    } catch (error) {
      return c.json({
        ok: false,
        error: 'local_control_unavailable',
        message: error instanceof Error ? error.message : String(error),
        cli: 'npm run ctl -- excubitor status --json',
      }, 503);
    }
  });

  app.post('/api/v1/excubitor/control', async (c) => {
    const body = await c.req.json().catch(() => ({}));
    const parsed = ExcubitorControlBodySchema.safeParse(body);
    if (!parsed.success) {
      return c.json({ error: 'invalid_body', detail: parsed.error.flatten() }, 400);
    }
    const actor = c.req.header('x-excubitor-actor') ?? 'anonymous';
    const isDeferred = parsed.data.action === 'stop' || parsed.data.action === 'restart';
    try {
      const response = await requestLocalControl({
        target: { kind: 'excubitor' },
        action: parsed.data.action,
        actor,
        dispatch: isDeferred ? 'prepare' : 'execute',
      }, { timeoutMs: 5_000 });
      if (isDeferred && response.state === 'accepted') {
        const commit = (): void => {
          void requestLocalControl({
            operation_id: response.operation_id,
            target: { kind: 'excubitor' },
            action: parsed.data.action,
            actor,
            dispatch: 'commit',
          }, { timeoutMs: 5_000 }).catch((error: unknown) =>
            logger.error(
              { operation_id: response.operation_id, err: error instanceof Error ? error.message : String(error) },
              'failed to commit deferred Excubitor lifecycle operation',
            ),
          );
        };
        const environment = c.env as unknown as {
          outgoing?: {
            once: (event: 'finish' | 'close', listener: () => void) => unknown;
            destroyed?: boolean;
            writableFinished?: boolean;
          };
        } | undefined;
        const outgoing = environment?.outgoing;
        if (outgoing) {
          // 応答が本当にクライアントへ届いた時だけ commit する。 クライアントが先に切断すると
          // ソケットは destroyed でも end() 完了で 'finish' が発火し得るため、 'close' 側で
          // 中断を確定させて commit を捨てる (切断した相手のために自分を再起動しない)。
          let aborted = outgoing.destroyed === true;
          outgoing.once('close', () => {
            if (outgoing.writableFinished !== true) aborted = true;
          });
          outgoing.once('finish', () => {
            if (aborted || outgoing.destroyed === true) return;
            commit();
          });
        } else {
          queueMicrotask(commit); // Hono in-memory/test adapter has no Node ServerResponse.
        }
      }
      const payload = { ...response, action: parsed.data.action };
      if (response.state === 'accepted') return c.json(payload, 202);
      if (response.ok) return c.json(payload, 200);
      return c.json(payload, 502);
    } catch (error) {
      return c.json({
        ok: false,
        error: 'local_control_unavailable',
        message: error instanceof Error ? error.message : String(error),
        cli: `npm run ctl -- excubitor ${parsed.data.action} --json`,
      }, 503);
    }
  });

  // MCP (Streamable HTTP, stateless)。 セッション毎 stdio プロセス (≈100MB×N) の置き換え。
  if (!nativeOwns('mcp')) app.route('/', buildMcpHttpRouter(`http://127.0.0.1:${backendPort()}`));
  // 段6d: AWS の計算ジョブ (窓口と見回り) は exe が持つ。
  const awsCompute = nativeOwns('aws-compute') ? null : createAwsComputeRuntime(currentDb(), sharedVault, () => !isSafeMode());
  if (awsCompute) app.route('/api/v1/aws-compute', awsCompute.router);
  if (colab) app.route('/api/v1/colab', colab.localRouter);

  if (overviewCache) app.route('/', overviewCache.router);
  app.route('/', buildReviewsRouter());
  if (!nativeGuards) app.route('/', buildSecurityReportsRouter(code => Boolean(findService(code))));

  // Corpus multi-hub backend (/api/hub/*)
  app.route('/', buildHubRouter());
  // Viewer HTTP and WebSocket traffic belongs exclusively to the DMZ worker.
  app.all('/viewer', (c) => c.notFound());
  app.all('/viewer/*', (c) => c.notFound());
  app.all('/api/v1/viewer/*', (c) => c.notFound());

  // ランチャー API (/api/v1/launch/* + /api/v1/projects)
  app.route('/', buildLaunchRouter(
    () => currentCatalog!,
    readDowntimeSummaries,
    (reason) => reloadCatalog(reason),
  ));

  // 設定 API (/api/v1/config/*)
  app.route('/', buildConfigRouter({ onDomainRootChanged: () => reloadCatalog('domain root change') }));
  app.route('/', buildTerminalRouter());

  // secret-agent (/api/v1/secrets/resolve — service code → resolved secret、 token 認証)
  app.route('/', buildSecretAgentRouter((code) => findService(code)?.infisical));

  // Vault (/api/v1/vault/* — 暗号化した環境変数と「使用する環境変数」)
  app.route('/', buildVaultRouter({
    vault: sharedVault,
    browserAllowlist,
  }));

  // 管制の PC の Postgres (/api/v1/local-postgres/* — initdb・ロール・パスワードの生成と Vault への保存)
  const localPostgres = new LocalPostgresSetup({ vault: sharedVault, port: () => findService(PG_LOCAL_CODE)?.port });
  app.route('/', buildLocalPostgresRouter(() => localPostgres));

  // 管制の PC のアプリ用 KVS (/api/v1/garnet-app/* — パスワードの生成と Vault への保存、garnet-app へはハッシュだけ)
  const garnetApp = new GarnetAppSetup({ vault: sharedVault, port: () => findService(GARNET_APP_CODE)?.port });
  app.route('/', buildGarnetAppRouter(() => garnetApp));

  // テスト用の Postgres と KVS (/api/v1/test-clusters/* — pg-test・garnet-test の資格情報の生成と Vault への保存)
  const testClusters = new TestClustersSetup({ vault: sharedVault, port: (code) => findService(code)?.port });
  app.route('/', buildTestClustersRouter(() => testClusters));

  // pg-local のバックアップ (/api/v1/pg-backup/* — 暗号化の鍵の生成と Vault への保存、戻す練習、戻す手順)。
  // 世代と戻した DB の写しは経過時間で消す。pg-backup の job が止まっていても消えるよう、本体でも 1 時間ごとに刈る。
  const pgBackup = new PgBackupAdmin({
    vault: sharedVault,
    port: () => findService(PG_LOCAL_CODE)?.port,
    jobEnv: () => findService(PG_BACKUP_CODE)?.env ?? {},
  });
  app.route('/', buildPgBackupRouter(() => pgBackup));
  if (!nativeOwns('pg-backup')) startPeriodicTask({
    run: async () => { await pgBackup.prune(); },
    intervalMs: () => 60 * 60 * 1000,
    initialDelayMs: 2 * 60 * 1000,
    onError: (err) => logger.warn({ err: err instanceof Error ? err.message : String(err) }, 'pg-backup prune failed'),
  });

  // アップデート確認・配信 (/api/v1/updates, /api/v1/services/:code/update)
  // exe が受け持つときは、起動時の全リポの git 確認ごと Node では行わない。
  const nativeUpdates = nativeOwns('updates');
  if (!nativeUpdates) app.route('/', buildUpdateRouter(() => currentCatalog!));
  app.route('/', buildDailyUpdateRouter());

  // 新規サービス候補の読み取り専用検出 (/api/v1/discovery)
  if (!nativeUpdates) app.route('/', buildDiscoveryRouter(() => currentCatalog!));

  // リリースビルド (/api/v1/releases — 自己完結ランナブル配布物の組み立て)
  app.route('/', buildReleaseRouter(() => currentCatalog));

  // ライブログ SSE (/api/v1/services/:code/logs, /api/v1/logs[/recent])
  if (!nativeLogs) {
    app.route('/', buildLogStreamRouter());
    app.route('/', buildLogQueryRouter());
  }

  // ポート衝突検知 (/api/v1/ports)。 同じリスナー一覧をサービス状態 API も使うので、
  // provider は 1 つだけ作って共有する (エンドポイントごとの実測を避ける)。
  const portReports = createPortReportProvider(() => currentCatalog!);
  app.route('/', buildPortsRouter(portReports));

  // メモリ監視 (/api/v1/memory/summary, /api/v1/memory/series)
  app.route('/', buildMemoryRouter(() => currentCatalog!));
  // 通信監視 (/api/v1/netwatch/status, /api/v1/netwatch/destinations)
  if (netwatchHandle) app.route('/', buildNetwatchRouter(netwatchHandle.snapshot));
  // 遮断 (/api/v1/netwatch/blocks)
  if (netwatchBlocking) app.route('/', buildBlockRouter(netwatchBlocking.service));
  // DNS フィルタ (/api/v1/dns-filter/status, /queries, /rules)
  if (dnsFilterHandle) app.route('/', buildDnsFilterRouter(dnsFilterHandle));
  app.route('/', buildProcessSnapshotRouter());

  // 他拠点連携 (/api/v1/peers/*, /api/v1/federation/* — 認証付きピア集約/操作、 メッシュ集約・担保)
  if (operationRunner && federationPublicRouter) {
    app.route('/', buildFederationRouter({
      getCatalog: () => currentCatalog!,
      getListenerStatus,
      runner: operationRunner,
      publicRouter: federationPublicRouter,
    }));
  }

  // Cloudflare Tunnel ルート管理 (/api/v1/cf-tunnel/* — allowlist 付きの狭い CF ブローカー)
  // と同ブローカーの Access アプリ / DNS (/api/v1/cf-access/*, /api/v1/cf-tunnel/dns)
  if (!nativeGuards) {
    app.route('/', buildCfTunnelRouter());
    app.route('/', buildCfAccessRouter());
    app.route('/', buildCfAccessPolicyRouter());
    app.route('/', buildCfAccessTokenHeaderRouter());
    app.route('/', buildCfRemovalRouter());
  }

  // 運用メタ (frontend が SafeMode バッジ等を出すため)。
  app.get(
    '/api/v1/system',
    /** @implements SPEC-SERVICE-RUNTIME-VERSION */
    async (c) => {
      return c.json({
        service: 'excubitor',
        safe_mode: isSafeMode(),
        log_safe_mode: isLogSafeMode(),
        service_mode: serviceMode,
        runtime_version: process.env[SERVICE_VERSION_ENV] ?? null,
        build_version: await cachedBuildVersion(),
      });
    },
  );

  // topology env (Excubitor が catalog から導出して全サービスに注入する URL/port)。
  app.get('/api/v1/topology', (c) => c.json({ env: getTopologyEnv() }));

  app.get('/api/v1/services', async (c) => {
    const rows = db().all(drizzleSql`
      SELECT
        s.id, s.code, s.name, s.catalog_snapshot, s.updated_at,
        si.state, si.pid, si.docker_id, si.last_seen_at,
        si.git_branch, si.git_hash, si.git_dirty, si.package_version, si.disk_version, si.reported_version, si.port,
        lh.ok AS health_ok, lh.probed_at AS health_checked_at, lh.detail AS health_detail_raw,
        h.hostname AS host_hostname, h.name AS host_name
      FROM services s
      LEFT JOIN service_instances si ON si.service_id = s.id
      LEFT JOIN liveness_history lh ON lh.id = (
        SELECT lh2.id
        FROM liveness_history lh2
        WHERE lh2.service_instance_id = si.id
        ORDER BY lh2.probed_at DESC, lh2.id DESC
        LIMIT 1
      )
      LEFT JOIN hosts h ON h.id = si.host_id
      WHERE s.is_active = 1
      ORDER BY s.code ASC
    `);
    const records = rows as unknown as Array<Record<string, unknown>>;
    const downtimeByCode = await readDowntimeSummaries(records.map((r) => String(r.code ?? '')), 24 * 60);
    const ownership = await portOwnershipByCode(portReports, records);
    return c.json({
      services: records.map((r) => serviceRowView(
        r,
        downtimeByCode.get(String(r.code ?? '')) ?? null,
        ownership.get(String(r.code ?? '')) ?? null,
      )),
    });
  });

  app.get('/api/v1/services/:code', async (c) => {
    const code = c.req.param('code');
    const rows = db().all(drizzleSql`
      SELECT
        s.id, s.code, s.name, s.catalog_snapshot, s.updated_at,
        si.id AS instance_id, si.state, si.pid, si.docker_id, si.last_seen_at,
        si.git_branch, si.git_hash, si.git_dirty, si.package_version, si.disk_version, si.reported_version, si.port,
        lh.ok AS health_ok, lh.probed_at AS health_checked_at, lh.detail AS health_detail_raw,
        h.hostname AS host_hostname, h.name AS host_name
      FROM services s
      LEFT JOIN service_instances si ON si.service_id = s.id
      LEFT JOIN liveness_history lh ON lh.id = (
        SELECT lh2.id
        FROM liveness_history lh2
        WHERE lh2.service_instance_id = si.id
        ORDER BY lh2.probed_at DESC, lh2.id DESC
        LIMIT 1
      )
      LEFT JOIN hosts h ON h.id = si.host_id
      WHERE s.code = ${code}
      LIMIT 1
    `) as Array<Record<string, unknown>>;
    if (rows.length === 0) return c.json({ error: 'not_found' }, 404);
    const r = rows[0]!;
    const downtime = (await readDowntimeSummaries([code], 24 * 60)).get(code) ?? null;
    const ownership = (await portOwnershipByCode(portReports, [r])).get(code) ?? null;
    return c.json({
      ...serviceRowView(r, downtime, ownership),
      id: r.id,
      instance_id: r.instance_id ?? null,
    });
  });

  app.get('/api/v1/services/:code/function-metrics', async (c) => {
    const code = c.req.param('code');
    const svc = findService(code);
    if (!svc) return c.json({ error: 'service_not_found', code }, 404);

    const baseUrl = serviceFunctionMetricBaseUrl(svc);
    if (!baseUrl) {
      return c.json({
        error: 'function_metrics_unavailable',
        code,
        message: 'service has no local port configured',
      }, 400);
    }

    const upstreamUrl = new URL('/v1/instrumentation/functions', baseUrl);
    copyFunctionMetricQuery(upstreamUrl, new URL(c.req.url).searchParams);

    let res: Response;
    try {
      res = await fetch(upstreamUrl, {
        headers: { accept: 'application/json' },
        signal: AbortSignal.timeout(FUNCTION_METRICS_TIMEOUT_MS),
      });
    } catch (err) {
      const message = err instanceof Error ? err.message : String(err);
      return c.json({
        error: 'function_metrics_request_failed',
        code,
        source_url: upstreamUrl.toString(),
        message,
      }, 502);
    }

    const body = await readUpstreamJsonOrText(res);
    if (!res.ok) {
      return c.json({
        error: 'function_metrics_upstream_failed',
        code,
        source_url: upstreamUrl.toString(),
        status: res.status,
        message: upstreamErrorMessage(body) ?? res.statusText,
        upstream: body,
      }, 502);
    }

    return c.json({
      code,
      source_url: upstreamUrl.toString(),
      snapshot: body,
    });
  });

  app.get('/api/v1/services/:code/logs/recent', (c) => {
    const code = c.req.param('code');
    const limitRaw = Number(c.req.query('limit') ?? 200);
    const limit = Math.max(1, Math.min(2000, isFinite(limitRaw) ? limitRaw : 200));
    return c.json({ logs: recentServiceLogLines(code, limit) });
  });

  // 稼働率の時系列 (liveness_history の ok 1/0)。 起動中サービスのメトリクスグラフ用。
  app.get('/api/v1/services/:code/liveness', async (c) => {
    const code = c.req.param('code');
    const windowMin = Math.max(1, Math.min(1440, Number(c.req.query('window_min') ?? 120)));
    const since = Date.now() - windowMin * 60_000;
    const rows = db().all(drizzleSql`
      SELECT lh.probed_at AS t, lh.ok AS ok
      FROM liveness_history lh
      JOIN service_instances si ON si.id = lh.service_instance_id
      JOIN services s ON s.id = si.service_id
      WHERE s.code = ${code} AND lh.probed_at >= ${since}
      ORDER BY lh.probed_at ASC
      LIMIT 2000
    `) as Array<{ t: number; ok: number }>;
    const series = rows.map((r) => ({ t: Number(r.t), ok: Number(r.ok) }));
    const sampleRatio = series.length > 0 ? series.reduce((a, s) => a + s.ok, 0) / series.length : null;
    const downtime = (await readDowntimeSummaries([code], windowMin)).get(code) ?? null;
    return c.json({
      code,
      window_min: windowMin,
      uptime_ratio: downtime?.uptime_ratio ?? sampleRatio,
      sample_uptime_ratio: sampleRatio,
      downtime,
      series,
    });
  });

  app.get('/api/v1/error-tasks', (c) => {
    const state = c.req.query('state');
    const rows = state
      ? db().all(drizzleSql`
          SELECT et.*, s.code AS service_code, s.name AS service_name
          FROM error_tasks et
          LEFT JOIN service_instances si ON si.id = et.service_instance_id
          LEFT JOIN services s ON s.id = si.service_id
          WHERE et.state = ${state}
          ORDER BY et.last_seen_at DESC
          LIMIT 200
        `)
      : db().all(drizzleSql`
          SELECT et.*, s.code AS service_code, s.name AS service_name
          FROM error_tasks et
          LEFT JOIN service_instances si ON si.id = et.service_instance_id
          LEFT JOIN services s ON s.id = si.service_id
          ORDER BY et.last_seen_at DESC
          LIMIT 200
        `);
    return c.json({ tasks: rows });
  });

  app.patch('/api/v1/error-tasks/:id', async (c) => {
    const id = c.req.param('id');
    const body = (await c.req.json().catch(() => ({}))) as {
      state?: 'open' | 'ack' | 'resolved' | 'dismissed' | 'snoozed';
      note?: string;
      snooze_until?: string;
    };
    const actor = c.req.header('x-excubitor-actor') ?? 'anonymous';
    const targetState = body.state ?? null;
    const snoozeMs = body.snooze_until ? new Date(body.snooze_until).getTime() : null;
    // Putting a task off anew without a time does not fall back on an earlier one, which may have passed.
    const { changes } = db().run(drizzleSql`
      UPDATE error_tasks
      SET state = COALESCE(${targetState}, state),
          note = COALESCE(${body.note ?? null}, note),
          snooze_until = CASE WHEN ${targetState} = 'snoozed' THEN ${snoozeMs} ELSE COALESCE(${snoozeMs}, snooze_until) END,
          triaged_by = ${actor},
          triaged_at = ${Date.now()},
          updated_at = ${Date.now()}
      WHERE id = ${id}
    `);
    if (changes === 0) return c.json({ error: 'not_found' }, 404);
    return c.json({ ok: true });
  });

  app.get('/api/v1/auto-fix/runs', (c) => {
    const taskId = c.req.query('error_task_id');
    const rows = taskId
      ? db().all(drizzleSql`
          SELECT * FROM auto_fix_runs
          WHERE error_task_id = ${taskId}
          ORDER BY created_at DESC
          LIMIT 50
        `)
      : db().all(drizzleSql`
          SELECT * FROM auto_fix_runs
          ORDER BY created_at DESC
          LIMIT 50
        `);
    return c.json({ runs: rows });
  });

  async function resolveTaskAndService(taskId: string): Promise<
    | { error: string; status: 400 | 404 }
    | { task: Record<string, unknown>; service: NonNullable<ReturnType<typeof findService>> }
  > {
    const taskRows = db().all(drizzleSql`
      SELECT et.id, et.summary, et.log_excerpt, s.code AS service_code, s.catalog_snapshot
      FROM error_tasks et
      LEFT JOIN service_instances si ON si.id = et.service_instance_id
      LEFT JOIN services s ON s.id = si.service_id
      WHERE et.id = ${taskId}
      LIMIT 1
    `) as Array<Record<string, unknown>>;
    if (taskRows.length === 0) return { error: 'not_found', status: 404 };
    const t = taskRows[0]!;
    const svcCode = t.service_code as string | null;
    if (!svcCode) return { error: 'no_service', status: 400 };
    const svc = findService(svcCode);
    if (!svc) return { error: 'service_not_in_catalog', status: 400 };
    if (!svc.auto_fix?.enabled) return { error: 'auto_fix_disabled', status: 400 };
    return { task: t, service: svc };
  }

  app.post('/api/v1/error-tasks/:id/auto-fix', async (c) => {
    const taskId = c.req.param('id');
    const resolved = await resolveTaskAndService(taskId);
    if ('error' in resolved) return c.json({ error: resolved.error }, resolved.status);
    const { task: t, service: svc } = resolved;
    const actor = c.req.header('x-excubitor-actor') ?? 'manual';
    try {
      const result = await runAutoFix({
        errorTaskId: taskId,
        service: svc,
        triggeredBy: actor,
        summary: t.summary as string,
        logExcerpt: (t.log_excerpt as string | null) ?? '',
      });
      return c.json({ ok: true, ...result });
    } catch (err) {
      if (err instanceof CheckoutDirtyError) return c.json({ error: 'checkout_dirty', message: err.message }, 409);
      return c.json({ error: 'auto_fix_failed', message: (err as Error).message }, 500);
    }
  });

  app.post('/api/v1/error-tasks/:id/investigate', async (c) => {
    const taskId = c.req.param('id');
    const resolved = await resolveTaskAndService(taskId);
    if ('error' in resolved) return c.json({ error: resolved.error }, resolved.status);
    const { task: t, service: svc } = resolved;
    const actor = c.req.header('x-excubitor-actor') ?? 'manual';
    try {
      const result = await runInvestigation({
        errorTaskId: taskId,
        service: svc,
        triggeredBy: actor,
        summary: t.summary as string,
        logExcerpt: (t.log_excerpt as string | null) ?? '',
      });
      return c.json({ ok: true, ...result });
    } catch (err) {
      return c.json({ error: 'investigate_failed', message: (err as Error).message }, 500);
    }
  });

  app.get('/api/v1/error-rules', (c) => {
    const rows = db().all(drizzleSql`SELECT * FROM error_rules ORDER BY name ASC`);
    return c.json({ rules: rows });
  });

  app.post('/api/v1/error-rules', async (c) => {
    const body = (await c.req.json()) as {
      name: string;
      pattern: string;
      pattern_type?: 'regex' | 'keyword';
      severity?: string;
      service_codes?: string[];
    };
    const id = randomUUID();
    const codes = body.service_codes ? JSON.stringify(body.service_codes) : null;
    db().run(drizzleSql`
      INSERT INTO error_rules (id, name, pattern, pattern_type, severity, service_codes)
      VALUES (${id}, ${body.name}, ${body.pattern}, ${body.pattern_type ?? 'regex'}, ${body.severity ?? 'error'}, ${codes})
    `);
    return c.json({ ok: true, id });
  });

  app.get('/api/v1/services/:code/android-status', async (c) => {
    const service = findService(c.req.param('code'));
    if (!service) return c.json({ error: 'not_found' }, 404);
    if (service.runtime !== 'android') return c.json({ error: 'not_android_service' }, 400);
    try {
      const response = await requestLocalControl({ target: { kind: 'service', code: service.code }, action: 'status', actor: 'excubitor-api' });
      if (response.payload?.kind === 'service-status') return c.json(response.payload);
      return c.json({ error: 'android_status_unavailable', detail: response.error?.message }, 502);
    } catch (error) {
      return c.json({ error: 'local_control_unavailable', detail: error instanceof Error ? error.message : String(error) }, 503);
    }
  });

  app.post('/api/v1/services/:code/control', async (c) => {
    const code = c.req.param('code');
    const svc = findService(code);
    if (!svc) return c.json({ error: 'not_found' }, 404);

    const body = await c.req.json().catch(() => ({}));
    const parsed = ControlBodySchema.safeParse(body);
    if (!parsed.success) {
      return c.json({ error: 'invalid_body', detail: parsed.error.flatten() }, 400);
    }
    if (svc.disabled && parsed.data.action !== 'stop') return c.json({ error: 'service_disabled' }, 400);
    const actor = c.req.header('x-excubitor-actor') ?? 'anonymous';
    const { action, build } = parsed.data;
    const result = build === 'never' && action !== 'stop'
      ? await controlServiceViaLocalTool(svc, action, actor, build)
      : await controlServiceViaLocalTool(svc, action, actor);
    void syncDockerInstances(currentCatalog!).catch((error: unknown) =>
      logger.warn({ err: error instanceof Error ? error.message : String(error) }, 'post-control docker sync failed'),
    );
    const payload = {
      ok: result.ok,
      action: parsed.data.action,
      exit_code: result.exit_code,
      command: result.command,
      stdout: result.stdout,
      stderr: result.stderr,
      ...(result.stdout_truncated ? { stdout_truncated: true } : {}),
      ...(result.stderr_truncated ? { stderr_truncated: true } : {}),
      ...(result.command_truncated ? { command_truncated: true } : {}),
      ...(result.local_control_error ? { error: `local_control_${result.local_control_error}` } : {}),
      cli: `npm run ctl -- service ${svc.code} ${parsed.data.action} --json`,
    };
    if (result.ok) return c.json(payload, 200);
    if (result.local_control_error === 'unavailable') return c.json(payload, 503);
    return c.json(payload, 502);
  });

  app.post('/api/v1/services/:code/emergency', async (c) => {
    const code = c.req.param('code');
    const svc = findService(code);
    if (!svc) return c.json({ error: 'not_found' }, 404);
    if (svc.disabled) return c.json({ error: 'service_disabled' }, 400);

    const body = await c.req.json().catch(() => ({}));
    const parsed = EmergencyBodySchema.safeParse(body);
    if (!parsed.success) {
      return c.json({ error: 'invalid_body', detail: parsed.error.flatten() }, 400);
    }
    const actor = c.req.header('x-excubitor-actor') ?? 'anonymous';
    const result = await emergencyServiceViaLocalTool(svc, parsed.data.action, actor, {
      ...(parsed.data.prompt ? { prompt: parsed.data.prompt } : {}),
      ...(parsed.data.port !== undefined ? { port: parsed.data.port } : {}),
    });
    db().run(drizzleSql`
      INSERT INTO audit_log (actor, action, target_type, target_id, payload)
      VALUES (
        ${actor},
        ${'service.emergency.' + parsed.data.action},
        ${'service'},
        ${svc.code},
        ${JSON.stringify({
          ok: result.ok,
          port: result.port,
          pids: result.pids,
          stdout_tail: result.stdout.slice(-500),
          stderr_tail: result.stderr.slice(-500),
        })}
      )
    `);
    void syncDockerInstances(currentCatalog!).catch((error: unknown) =>
      logger.warn({ err: error instanceof Error ? error.message : String(error) }, 'post-emergency docker sync failed'),
    );
    const payload = {
      ...result,
      ...(result.local_control_error ? { error: `local_control_${result.local_control_error}` } : {}),
      cli: `npm run ctl -- service ${svc.code} ${parsed.data.action} --json${parsed.data.port ? ` --port=${parsed.data.port}` : ''}`,
    };
    if (result.ok) return c.json(payload, 200);
    if (result.local_control_error === 'unavailable') return c.json(payload, 503);
    return c.json(payload, 502);
  });

  const intrusionRuntime = netwatchHandle && await startIntrusionRuntime(currentCatalog, netwatchHandle.snapshot);
  if (intrusionRuntime) app.route('/', intrusionRuntime.router);

  // ─── built Web UI (frontend/dist) 配信 ─────────────────────
  // vite dev サーバ常駐 (~130MB) を不要にする。 API ルートに一致しなかった GET だけが
  // ここに落ちる。 dist 未ビルドなら従来どおり 404 (API には影響しない)。
  if (existsSync('./frontend/dist')) {
    app.use('*', serveStatic({ root: './frontend/dist' }));
  }

  // 段5i: exe が一覧を書くときは、 ここでは書かない (書き手は 1 つだけ)。
  const stopViewerPublication = nativeOwns('viewer') ? () => {} : startViewerManifestPublisher(
    'data/viewer-manifest.json', () => currentCatalog!, readCorpusPrefs,
    () => logger.warn('Viewer directory publication failed; DMZ lease will expire'),
    async () => {
      // Reuse display attributes without running the unused downtime history
      // aggregation. The DMZ never receives or calls the management API.
      return monitorSnapshotSchema.parse({ projects: await readProjectView(currentCatalog!) });
    },
  );
  return {
    router: app,
    shutdown: async () => {
      await awsCompute?.stop();
      try { await colab?.close(); }
      catch { logger.error('Colab shutdown failed; recovery will inspect its journal'); }
      try { await intrusionRuntime?.stop(); }
      catch { logger.error('intrusion shutdown failed; crash marker remains closed on restart'); }
      stopViewerPublication();
      overviewCache?.stop();
      federationPayloadCache.stop();
      // 監視・スキャン系のみ停止する。 spawn したサービスは detached なので
      // ここでは kill しない (= Excubitor 再起動でサービスを道連れにしない)。
      // 明示停止は stop API / launcher stop からのみ行う。
      try { watcherHandle?.stop?.(); } catch { /* noop */ }
      try { fragmentWatcherHandle?.stop?.(); } catch { /* noop */ }
      try { scannerHandle?.stop?.(); } catch { /* noop */ }
      try { dispatchHandle.stop(); } catch { /* best-effort shutdown */ }
      snoozeHandle?.stop();
      try { errorDetectorHandle.stop(); } catch { /* best-effort shutdown */ }
      try { memoryHandle?.stop?.(); } catch { /* noop */ }
      try { netwatchHandle?.stop(); } catch { /* best-effort shutdown */ }
      try { netwatchBlocking?.stop(); } catch { /* best-effort shutdown */ }
      try {
        await dnsFilterHandle?.stop();
      } catch (err) {
        logger.warn({ err: (err as Error).message }, 'dns filter stop failed');
      }
      try { processSnapshotHandle.stop(); } catch { /* noop */ }
      try { retentionHandle?.stop?.(); } catch { /* noop */ }
      try { peerPollerHandle.stop(); } catch { /* best-effort shutdown */ }
      try { operationRunner?.stop(); } catch { /* best-effort shutdown */ }
      try {
        await federationListener?.close();
      } catch (err) {
        logger.warn({ err: (err as Error).message }, 'federation listener close failed');
      }
      try { parquetHandle.stop(); } catch { /* noop */ }
      try { fileTailHandle.stop(); } catch { /* noop */ }
      try {
        await processLogTailHandle.stop();
      } catch (err) {
        logger.warn({ err: (err as Error).message }, 'process log tail stop failed');
      }
      try {
        await downtimeWorker?.close();
      } catch (err) {
        logger.warn({ err: (err as Error).message }, 'downtime worker close failed');
      }
    },
  };
}

