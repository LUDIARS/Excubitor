/**
 * App KVS setup API (loopback main listener only; never on the federation listener).
 *
 *   GET  /api/v1/garnet-app        install / port / Vault entry names (no values)
 *   POST /api/v1/garnet-app/users  { rotate?: string[] }  passwords, hashes for garnet-app, URLs, bindings
 *
 * One operation at a time.
 */
import { Hono } from 'hono';
import { z } from 'zod';
import { createNamedLogger } from '../shared/logger.js';
import type { GarnetAppSetup } from './setup.js';
import { KVS_USERS } from './users.js';

const logger = createNamedLogger('excubitor.garnet-app');
const UsersBody = z.object({ rotate: z.array(z.enum(KVS_USERS.map((user) => user.name) as [string, ...string[]])).max(KVS_USERS.length).optional() }).strict();

export function buildGarnetAppRouter(setup: () => GarnetAppSetup): Hono {
  const app = new Hono();
  let busy = false;

  app.get('/api/v1/garnet-app', async (c) => c.json(await setup().status()));
  app.post('/api/v1/garnet-app/users', async (c) => {
    const parsed = UsersBody.safeParse(await c.req.json().catch(() => ({})));
    if (!parsed.success) return c.json({ error: 'invalid_body' }, 400);
    if (busy) return c.json({ error: 'busy', message: 'another garnet-app operation is running' }, 409);
    busy = true;
    try {
      const result = await setup().applyUsers({ rotate: parsed.data.rotate });
      logger.info({ operation: 'users', result }, 'garnet-app operation finished');
      return c.json(result);
    } catch (error) {
      const message = error instanceof Error ? error.message : String(error);
      logger.warn({ operation: 'users', message }, 'garnet-app operation failed');
      return c.json({ error: 'failed', message }, 500);
    } finally {
      busy = false;
    }
  });
  return app;
}
