/**
 * Local control DB setup API (loopback main listener only; never on the federation listener).
 *
 *   GET  /api/v1/local-postgres             install / cluster / port / Vault entry names (no values)
 *   POST /api/v1/local-postgres/initialize  initdb once (generated superuser password), rewrite settings
 *   POST /api/v1/local-postgres/roles       { rotate?: string[] }  roles, databases, passwords, URLs, bindings
 *
 * One operation at a time: the secret launcher folder is shared per program.
 */
import { Hono } from 'hono';
import { z } from 'zod';
import { createNamedLogger } from '../shared/logger.js';
import { ROLES } from './roles.js';
import type { LocalPostgresSetup } from './setup.js';

const logger = createNamedLogger('excubitor.local-postgres');
const RolesBody = z.object({ rotate: z.array(z.enum(ROLES.map((role) => role.name) as [string, ...string[]])).max(ROLES.length).optional() }).strict();

export function buildLocalPostgresRouter(setup: () => LocalPostgresSetup): Hono {
  const app = new Hono();
  let busy = false;

  const exclusive = async (c: { json: (body: unknown, status?: 409 | 500) => Response }, operation: string, run: () => Promise<unknown>) => {
    if (busy) return c.json({ error: 'busy', message: 'another local-postgres operation is running' }, 409);
    busy = true;
    try {
      const result = await run();
      logger.info({ operation, result }, 'local-postgres operation finished');
      return c.json(result);
    } catch (error) {
      const message = error instanceof Error ? error.message : String(error);
      logger.warn({ operation, message }, 'local-postgres operation failed');
      return c.json({ error: 'failed', message }, 500);
    } finally {
      busy = false;
    }
  };

  app.get('/api/v1/local-postgres', async (c) => c.json(await setup().status()));
  app.post('/api/v1/local-postgres/initialize', (c) => exclusive(c, 'initialize', () => setup().initialize()));
  app.post('/api/v1/local-postgres/roles', async (c) => {
    const parsed = RolesBody.safeParse(await c.req.json().catch(() => ({})));
    if (!parsed.success) return c.json({ error: 'invalid_body' }, 400);
    return exclusive(c, 'roles', () => setup().applyRoles({ rotate: parsed.data.rotate }));
  });
  return app;
}
