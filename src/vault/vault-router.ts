/**
 * Vault の管理 API (loopback の本体のみ。拠点間リスナーには載せない)。
 *
 *   GET    /api/v1/vault                           名前・更新日時・区分・紐付け・取得元
 *   PUT    /api/v1/vault/entries/:name             { value }  機密値を登録 / 差し替え
 *   PUT    /api/v1/vault/entries/:name/visibility  { visibility }  区分を変更
 *   GET / PUT / DELETE /api/v1/vault/shared/...    共有値の一覧・取得・登録・削除
 *   DELETE /api/v1/vault/entries/:name
 *   PUT    /api/v1/vault/bindings/:code            { names }  サービスが使う環境変数
 *   PUT    /api/v1/vault/overrides/:code           { names }  拠点の上書き: 本社の値より優先する環境変数 (空で外す)
 *   PUT    /api/v1/vault/source                    { peer_id } 拠点: 値を受け取る本社 (null で本社扱い)
 *
 * 機密エントリの平文を返す口は作らない。値を確かめたいときは差し替える。
 */

import { Hono } from 'hono';
import { z } from 'zod';
import { createNamedLogger } from '../shared/logger.js';
import { getPeer } from '../federation/store.js';
import type { BrowserAllowlist } from '../security/browser-allowlist.js';
import { VaultError, type Vault } from './vault.js';
import { VaultVisibilitySchema } from './vault-store.js';
import { VAULT_VISIBILITY_PATH, vaultVisibilityOriginGuard } from './vault-visibility-origin.js';

const logger = createNamedLogger('excubitor.vault.router');

const ValueSchema = z.object({ value: z.string() }).strict();
const VisibilitySchema = z.object({ visibility: VaultVisibilitySchema }).strict();
const BindingsSchema = z.object({ names: z.array(z.string()).max(256) });
const SourceSchema = z.object({ peer_id: z.string().min(1).nullable() });
const ProjectSchema = z.object({ name: z.string().trim().min(1).max(128) });

export interface VaultRouterDeps {
  vault: () => Vault;
  /** 取得元に指定できるピアか (既定: 登録済み)。 */
  peerExists?: (id: string) => boolean;
  browserAllowlist?: BrowserAllowlist;
}

export function buildVaultRouter(deps: VaultRouterDeps): Hono {
  const app = new Hono();
  const peerExists = deps.peerExists ?? ((id: string) => getPeer(id) !== null);
  app.get('/api/v1/vault', (c) => c.json(deps.vault().status()));

  const scoped = (project: string | undefined): Vault => {
    const vault = deps.vault();
    if (project === undefined) return vault;
    if (!vault.status().projects.some((p) => p.id === project)) throw new VaultError('invalid_project', 'unknown project Vault');
    return vault.forProject(project);
  };

  app.put('/api/v1/vault/projects/:id', async (c) => {
    const parsed = ProjectSchema.safeParse(await c.req.json().catch(() => null));
    const id = c.req.param('id');
    if (!parsed.success || id.length > 128 || !id.trim()) return c.json({ error: 'invalid_body' }, 400);
    deps.vault().registerProject(id, parsed.data.name);
    return c.json({ ok: true });
  });

  app.put('/api/v1/vault/entries/:name', async (c) => {
    const parsed = ValueSchema.safeParse(await c.req.json().catch(() => null));
    if (!parsed.success) return c.json({ error: 'invalid_body' }, 400);
    return handle(c, async () => {
      await scoped(c.req.query('project')).setEntry(c.req.param('name'), parsed.data.value);
      logger.info({ entry_name: c.req.param('name') }, 'vault entry saved');
      return { ok: true };
    });
  });

  app.put(VAULT_VISIBILITY_PATH, vaultVisibilityOriginGuard(deps.browserAllowlist), async (c) => {
    const parsed = VisibilitySchema.safeParse(await c.req.json().catch(() => null));
    if (!parsed.success) return c.json({ error: 'invalid_body' }, 400);
    return handle(c, async () => {
      const name = c.req.param('name');
      const project = c.req.query('project');
      const to = parsed.data.visibility;
      const from = scoped(project).setVisibility(name, to);
      if (from === undefined) return c.json({ error: 'not_found' }, 404);
      if (from !== to) logger.info({ entry_name: name, project, from, to, actor: 'excubitor_web_ui' }, 'vault visibility changed');
      return { ok: true };
    });
  });

  app.get('/api/v1/vault/shared', (c) => handle(c, async () => {
    c.header('Cache-Control', 'no-store');
    return { entries: await scoped(c.req.query('project')).sharedEntries() };
  }));

  app.get('/api/v1/vault/shared/:name', (c) => handle(c, async () => {
    c.header('Cache-Control', 'no-store');
    const [entry] = await scoped(c.req.query('project')).sharedEntries(c.req.param('name'));
    return entry ?? c.json({ error: 'not_found' }, 404);
  }));

  app.put('/api/v1/vault/shared/:name', async (c) => {
    const parsed = ValueSchema.safeParse(await c.req.json().catch(() => null));
    if (!parsed.success) return c.json({ error: 'invalid_body' }, 400);
    return handle(c, async () => {
      await scoped(c.req.query('project')).setSharedEntry(c.req.param('name'), parsed.data.value);
      return { ok: true };
    });
  });

  app.delete('/api/v1/vault/shared/:name', (c) => handle(c, async () => {
    const deleted = scoped(c.req.query('project')).deleteSharedEntry(c.req.param('name'));
    return deleted ? c.json({ ok: true }) : c.json({ error: 'not_found' }, 404);
  }));

  app.delete('/api/v1/vault/entries/:name', (c) => handle(c, async () => {
    const existed = scoped(c.req.query('project')).deleteEntry(c.req.param('name'));
    if (existed) logger.info({ entry_name: c.req.param('name') }, 'vault entry deleted');
    return existed ? c.json({ ok: true }) : c.json({ error: 'not_found' }, 404);
  }));

  app.put('/api/v1/vault/bindings/:code', async (c) => {
    const parsed = BindingsSchema.safeParse(await c.req.json().catch(() => null));
    if (!parsed.success) return c.json({ error: 'invalid_body' }, 400);
    return handle(c, async () => {
      const project = c.req.query('project');
      if (project !== undefined) deps.vault().setProjectBindings(project, c.req.param('code'), parsed.data.names);
      else deps.vault().setBindings(c.req.param('code'), parsed.data.names);
      return { ok: true };
    });
  });

  app.put('/api/v1/vault/overrides/:code', async (c) => {
    const parsed = BindingsSchema.safeParse(await c.req.json().catch(() => null));
    if (!parsed.success) return c.json({ error: 'invalid_body' }, 400);
    return handle(c, async () => {
      deps.vault().setOverrides(c.req.param('code'), parsed.data.names);
      logger.info({ code: c.req.param('code'), names: parsed.data.names }, 'vault site overrides saved');
      return { ok: true };
    });
  });

  app.put('/api/v1/vault/source', async (c) => {
    const parsed = SourceSchema.safeParse(await c.req.json().catch(() => null));
    if (!parsed.success) return c.json({ error: 'invalid_body' }, 400);
    if (parsed.data.peer_id && !peerExists(parsed.data.peer_id)) return c.json({ error: 'unknown_peer' }, 400);
    deps.vault().setSourcePeer(parsed.data.peer_id);
    return c.json({ ok: true });
  });

  return app;
}

async function handle(
  c: { json: (body: unknown, status?: 400 | 409) => Response },
  run: () => Promise<unknown>,
): Promise<Response> {
  try {
    const result = await run();
    return result instanceof Response ? result : c.json(result);
  } catch (error) {
    if (error instanceof VaultError) {
      const conflict = error.code === 'secret_entry_exists' || error.code === 'shared_entry_exists';
      return c.json({ error: error.code, message: error.message }, conflict ? 409 : 400);
    }
    throw error;
  }
}
