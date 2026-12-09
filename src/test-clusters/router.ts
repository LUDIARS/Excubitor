/**
 * Test cluster credentials API (loopback main listener only; never on the federation listener).
 *
 *   GET  /api/v1/test-clusters              ports / Vault entry names (no values)
 *   POST /api/v1/test-clusters/credentials  { rotate?: ("pg-test"|"garnet-test")[] }  passwords, verifier, hashes, URLs, bindings
 *
 * One operation at a time.
 */
import { Hono } from 'hono';
import { z } from 'zod';
import { createNamedLogger } from '../shared/logger.js';
import { CLUSTER_CODES } from './accounts.js';
import type { TestClustersSetup } from './setup.js';

const logger = createNamedLogger('excubitor.test-clusters');
const CredentialsBody = z.object({ rotate: z.array(z.enum(CLUSTER_CODES)).max(CLUSTER_CODES.length).optional() }).strict();

export function buildTestClustersRouter(setup: () => TestClustersSetup): Hono {
  const app = new Hono();
  let busy = false;

  app.get('/api/v1/test-clusters', async (c) => c.json(await setup().status()));
  app.post('/api/v1/test-clusters/credentials', async (c) => {
    const parsed = CredentialsBody.safeParse(await c.req.json().catch(() => ({})));
    if (!parsed.success) return c.json({ error: 'invalid_body' }, 400);
    if (busy) return c.json({ error: 'busy', message: 'another test-clusters operation is running' }, 409);
    busy = true;
    try {
      const result = await setup().applyCredentials({ rotate: parsed.data.rotate });
      logger.info({ operation: 'credentials', result }, 'test-clusters operation finished');
      return c.json(result);
    } catch (error) {
      const message = error instanceof Error ? error.message : String(error);
      logger.warn({ operation: 'credentials', message }, 'test-clusters operation failed');
      return c.json({ error: 'failed', message }, 500);
    } finally {
      busy = false;
    }
  });
  return app;
}
