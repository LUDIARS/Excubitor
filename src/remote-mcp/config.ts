/**
 * リモート MCP (Duet 向け) の運用設定を読む。
 *
 * 公開設定は Excubitor runtime config の `remote_mcp:` セクションから読む。個人データと
 * Cloudflare の識別子は git 管理の YAML に置かず、次の env から補う (YAML に書けばそちらが優先):
 *   - 本人の email: env `EXCUBITOR_REMOTE_MCP_ALLOWED_EMAILS` (カンマ区切り、Vault で注入)
 *   - Access の team / AUD: env `EXCUBITOR_SERVICE_CONFIG_JSON` の `cloudflareAccess`
 *     (Cloudflare ブローカーが Access アプリを作ったときに runtime-config へ書き、Ex が起動時に注入する)
 * 秘密 (OAuth client secret) は env `EXCUBITOR_REMOTE_MCP_CLIENT_SECRET` (Vault) だけから読む。
 * 下流 (Ex 本体 / Concordia) の URL は Ex が topology で注入する `<CODE>_URL` を使い、ポート番号を持たない。
 * 必須項目が欠けていたら起動を拒否する (無言で既定値に逃げない)。
 *
 * @implements SPEC-EX-REMOTE-MCP-DUET
 */

import { z } from 'zod';

import { DEFAULT_RUNTIME_CONFIG_PATH, readRuntimeConfig } from '../catalog/runtime-config.js';
import { parseAccessJwtConfig } from '../security/cf-access-jwt.js';

export const CONTROL_ACTIONS = ['start', 'stop', 'restart'] as const;
export type ControlAction = (typeof CONTROL_ACTIONS)[number];

/** allowed_services で「個別に書いていない全サービス」を表すキー。 */
export const ANY_SERVICE = '*';

const SERVICE_KEY = /^(?:\*|[a-z0-9][a-z0-9._-]{0,63})$/;
const EMAIL = /^[^\s@]+@[^\s@]+\.[^\s@]+$/;

const EmailsSchema = z.array(z.string().regex(EMAIL)).min(1).max(4);
const AccessSchema = z.object({
  team_domain: z.string().min(1),
  audience: z.string().min(1),
});

const RemoteMcpYamlSchema = z.object({
  /** 外から見える origin (例 https://mcp.example.com)。末尾の `/` は付けない。 */
  public_base_url: z.string().url().refine(
    (value) => value.startsWith('https://') && !value.endsWith('/'),
    'public_base_url must be https:// without a trailing slash',
  ),
  /** claude.ai の「自分の OAuth client」に入れる client ID。事前登録はこの 1 件だけ。 */
  client_id: z.string().min(8).max(128),
  redirect_uris: z.array(z.string().url()).min(1).default(['https://claude.ai/api/mcp/auth_callback']),
  /** 同意できる本人の email。省略時は env EXCUBITOR_REMOTE_MCP_ALLOWED_EMAILS。 */
  allowed_emails: EmailsSchema.optional(),
  /** `/oauth/authorize` を守る Cloudflare Access アプリ。省略時は runtime-config の cloudflareAccess。 */
  access: AccessSchema.optional(),
  access_token_ttl_sec: z.number().int().min(60).max(3600).default(600),
  refresh_token_ttl_sec: z.number().int().min(3600).max(90 * 86400).default(30 * 86400),
  db_path: z.string().min(1).default('data/remote-mcp.sqlite'),
  /**
   * 操作を許すサービスと操作。`"*"` は個別に書いていない全サービスの既定。どちらにも無ければ拒否する。
   * Excubitor 自身と cloudflared は書いても拒否する (policy.ts)。
   */
  allowed_services: z.record(
    z.string().regex(SERVICE_KEY),
    z.array(z.enum(CONTROL_ACTIONS)).min(1),
  ).default({}),
  spawn: z.object({
    /** Concordia の spawn テンプレート名 (provider はテンプレートが決める)。 */
    templates: z.array(z.string().min(1).max(128)).default([]),
    projects: z.array(z.string().min(1).max(128)).default([]),
  }).default({ templates: [], projects: [] }),
  rate_limits: z.object({
    read: z.number().int().positive().default(60),
    control: z.number().int().positive().default(10),
    spawn: z.number().int().positive().default(3),
    oauth: z.number().int().positive().default(30),
  }).default({ read: 60, control: 10, spawn: 3, oauth: 30 }),
});

type RemoteMcpYaml = z.infer<typeof RemoteMcpYamlSchema>;

/** 補完後の設定 (email と Access は必ずある)。 */
export type RemoteMcpSection = Omit<RemoteMcpYaml, 'allowed_emails' | 'access'> & {
  allowed_emails: string[];
  access: z.infer<typeof AccessSchema>;
};

export interface RemoteMcpConfig extends RemoteMcpSection {
  clientSecret: string;
  excubitorUrl: string;
  concordiaUrl: string | null;
  /**
   * Concordia の起動口に付けるリモート呼び出し元トークン (Concordia の env と同じ `CONCORDIA_REMOTE_CALLER_TOKEN`、Vault)。
   * spawn を使う設定のときだけ要る。一致すると Concordia は起動を本人の操作 (`self`) として受ける。
   */
  concordiaCallerToken: string | null;
  listenPort: number;
}

function emailsFromEnv(env: NodeJS.ProcessEnv): string[] {
  const raw = env.EXCUBITOR_REMOTE_MCP_ALLOWED_EMAILS?.trim();
  if (!raw) {
    throw new Error('allowed emails are not set: put remote_mcp.allowed_emails or env EXCUBITOR_REMOTE_MCP_ALLOWED_EMAILS (Vault)');
  }
  const parsed = EmailsSchema.safeParse(raw.split(',').map((value) => value.trim()).filter(Boolean));
  if (!parsed.success) throw new Error('EXCUBITOR_REMOTE_MCP_ALLOWED_EMAILS must be 1-4 comma separated emails');
  return parsed.data;
}

function accessFromEnv(env: NodeJS.ProcessEnv): RemoteMcpSection['access'] {
  const missing = 'Cloudflare Access is not set: create the Access app via /api/v1/cf-access/apps (service excubitor-remote-mcp) or put remote_mcp.access';
  const raw = env.EXCUBITOR_SERVICE_CONFIG_JSON;
  if (!raw) throw new Error(missing);
  let parsedJson: unknown;
  try {
    parsedJson = JSON.parse(raw);
  } catch {
    throw new Error('EXCUBITOR_SERVICE_CONFIG_JSON is not valid JSON');
  }
  const access = parseAccessJwtConfig((parsedJson as Record<string, unknown> | null)?.cloudflareAccess);
  if (!access) throw new Error(missing);
  return { team_domain: access.teamDomain, audience: access.audience };
}

/** `remote_mcp:` セクションを検証し、YAML に無い email / Access を env から補う。 */
export function parseRemoteMcpSection(raw: unknown, env: NodeJS.ProcessEnv = {}): RemoteMcpSection {
  if (raw == null) throw new Error('remote_mcp: section is missing in the Excubitor runtime config');
  const yaml = RemoteMcpYamlSchema.parse(raw);
  return {
    ...yaml,
    allowed_emails: yaml.allowed_emails ?? emailsFromEnv(env),
    access: yaml.access ?? accessFromEnv(env),
  };
}

function requireLoopbackUrl(name: string, value: string | undefined): string {
  if (!value) throw new Error(`${name} is not set (Excubitor injects it from the catalog topology)`);
  const url = new URL(value);
  if (url.protocol !== 'http:' || !['127.0.0.1', 'localhost', '[::1]'].includes(url.hostname)) {
    throw new Error(`${name} must be a loopback http URL`);
  }
  return value.replace(/\/$/, '');
}

/** runtime config と env から起動に要る設定を組み立てる。欠けていれば例外。 */
export function loadRemoteMcpConfig(
  env: NodeJS.ProcessEnv = process.env,
  path = DEFAULT_RUNTIME_CONFIG_PATH,
): RemoteMcpConfig {
  const section = parseRemoteMcpSection(readRuntimeConfig(path).remote_mcp, env);
  const clientSecret = env.EXCUBITOR_REMOTE_MCP_CLIENT_SECRET ?? '';
  if (clientSecret.length < 32) {
    throw new Error('EXCUBITOR_REMOTE_MCP_CLIENT_SECRET must be set (32+ chars, from Vault)');
  }
  const port = Number(env.EXCUBITOR_REMOTE_MCP_PORT);
  if (!Number.isInteger(port) || port <= 0 || port > 65535) {
    throw new Error('EXCUBITOR_REMOTE_MCP_PORT is not set (Excubitor injects it from the catalog)');
  }
  // spawn を使わない設定 (templates が空) なら Concordia は要らない。
  const usesSpawn = section.spawn.templates.length > 0;
  const concordiaCallerToken = env.CONCORDIA_REMOTE_CALLER_TOKEN?.trim() ?? '';
  if (usesSpawn && concordiaCallerToken.length < 32) {
    throw new Error('CONCORDIA_REMOTE_CALLER_TOKEN must be set (32+ chars, from Vault, same value as Concordia) when remote_mcp.spawn.templates is not empty');
  }
  return {
    ...section,
    clientSecret,
    excubitorUrl: requireLoopbackUrl('EXCUBITOR_URL', env.EXCUBITOR_URL),
    concordiaUrl: usesSpawn ? requireLoopbackUrl('CONCORDIA_URL', env.CONCORDIA_URL) : null,
    concordiaCallerToken: usesSpawn ? concordiaCallerToken : null,
    listenPort: port,
  };
}

/** MCP の resource (= access token の audience)。 */
export function resourceUrl(config: Pick<RemoteMcpSection, 'public_base_url'>): string {
  return `${config.public_base_url}/mcp`;
}
