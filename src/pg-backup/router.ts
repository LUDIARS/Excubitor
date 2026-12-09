/**
 * Backup API (loopback main listener only; never on the federation listener).
 *
 *   GET  /api/v1/pg-backup                          retention check, Vault entry names (no values), generations, restores, last drill
 *   POST /api/v1/pg-backup/key                      { rotate?: boolean }  generate the key into Vault, bind it to pg-backup
 *   POST /api/v1/pg-backup/prune                    remove generations and restored copies past their age
 *   POST /api/v1/pg-backup/drill                    { generation?, database? }  restore into a throwaway DB, compare counts, drop it
 *   POST /api/v1/pg-backup/restore                  { database, generation? }  restore into <db>_restore_<time>
 *   POST /api/v1/pg-backup/restore/:id/step         { step }  record a step done on the restored DB
 *   POST /api/v1/pg-backup/restore/:id/publish      swap it in (every step done, nothing connected)
 *   POST /api/v1/pg-backup/restore/:id/discard      drop the restored DB, or after publishing the replaced one
 *
 * One operation at a time.
 */
import { Hono } from 'hono';
import { z } from 'zod';
import { createNamedLogger } from '../shared/logger.js';
import type { PgBackupAdmin } from './admin.js';
import { BACKUP_DATABASES } from './policy.js';

const logger = createNamedLogger('excubitor.pg-backup');
const DatabaseName = z.enum(BACKUP_DATABASES.map((db) => db.name) as [string, ...string[]]);
const Stamp = z.string().regex(/^\d{8}T\d{6}Z$/);
const KeyBody = z.object({ rotate: z.boolean().optional() }).strict();
const DrillBody = z.object({ generation: Stamp.optional(), database: DatabaseName.optional() }).strict();
const RestoreBody = z.object({ database: DatabaseName, generation: Stamp.optional() }).strict();
const StepBody = z.object({ step: z.string().regex(/^[a-z0-9-]{1,64}$/) }).strict();
const RestoreId = z.string().regex(/^[a-z_]+_restore_\d{14}$/);

export function buildPgBackupRouter(admin: () => PgBackupAdmin): Hono {
  const app = new Hono();
  let busy = false;

  const exclusive = async (c: { json: (body: unknown, status?: 409 | 500) => Response }, operation: string, run: () => Promise<unknown>) => {
    if (busy) return c.json({ error: 'busy', message: 'another pg-backup operation is running' }, 409);
    busy = true;
    try {
      const result = await run();
      logger.info({ operation }, 'pg-backup operation finished');
      return c.json(result);
    } catch (error) {
      const message = error instanceof Error ? error.message : String(error);
      logger.warn({ operation, message }, 'pg-backup operation failed');
      return c.json({ error: 'failed', message }, 500);
    } finally {
      busy = false;
    }
  };
  const body = async <T>(c: { req: { json: () => Promise<unknown> } }, schema: z.ZodType<T>) => schema.safeParse(await c.req.json().catch(() => ({})));

  app.get('/api/v1/pg-backup', async (c) => c.json(await admin().status()));
  app.post('/api/v1/pg-backup/key', async (c) => {
    const parsed = await body(c, KeyBody);
    if (!parsed.success) return c.json({ error: 'invalid_body' }, 400);
    return exclusive(c, 'key', () => admin().applyKey(parsed.data));
  });
  app.post('/api/v1/pg-backup/prune', (c) => exclusive(c, 'prune', () => admin().prune()));
  app.post('/api/v1/pg-backup/drill', async (c) => {
    const parsed = await body(c, DrillBody);
    if (!parsed.success) return c.json({ error: 'invalid_body' }, 400);
    return exclusive(c, 'drill', () => admin().drill(parsed.data));
  });
  app.post('/api/v1/pg-backup/restore', async (c) => {
    const parsed = await body(c, RestoreBody);
    if (!parsed.success) return c.json({ error: 'invalid_body' }, 400);
    return exclusive(c, 'restore', () => admin().restore(parsed.data));
  });
  app.post('/api/v1/pg-backup/restore/:id/:action', async (c) => {
    const id = RestoreId.safeParse(c.req.param('id'));
    if (!id.success) return c.json({ error: 'invalid_id' }, 400);
    const action = c.req.param('action');
    if (action === 'step') {
      const parsed = await body(c, StepBody);
      if (!parsed.success) return c.json({ error: 'invalid_body' }, 400);
      return exclusive(c, 'step', () => admin().markStep(id.data, parsed.data.step));
    }
    if (action === 'publish') return exclusive(c, 'publish', () => admin().publish(id.data));
    if (action === 'discard') return exclusive(c, 'discard', () => admin().discard(id.data));
    return c.json({ error: 'not_found' }, 404);
  });
  return app;
}
