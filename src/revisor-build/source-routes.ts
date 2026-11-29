import { isAbsolute } from 'node:path';
import { Hono } from 'hono';
import { ZodError } from 'zod';
import type { Catalog } from '../catalog/loader.js';
import { isLocalHttpRequest } from '../security/local-http.js';
import { RequestId } from './protocol.js';
import { revisorRoot } from './revisor.js';
import { dispatchBuild } from './source.js';

export function buildRevisorSourceRoutes(getCatalog: () => Catalog): Hono {
  const app = new Hono();
  app.post('/api/v1/revisor-builds/:id/:action', async (c) => {
    if (!isLocalHttpRequest(c)) return c.json({ error: 'loopback_required' }, 403);
    const action = c.req.param('action');
    if (action !== 'dispatch' && action !== 'reconcile') return c.json({ error: 'unknown_action' }, 404);
    const requestId = RequestId.safeParse(c.req.param('id'));
    if (!requestId.success) return c.json({ error: 'invalid_build_request_id' }, 400);
    const exchange = process.env.EXCUBITOR_REVISOR_BUILD_EXCHANGE;
    if (!exchange || !isAbsolute(exchange)) return c.json({ error: 'revisor_build_exchange_not_configured' }, 503);
    try {
      const reply = await dispatchBuild({
        requestId: requestId.data, exchange, revisor: revisorRoot(getCatalog()),
        peerId: process.env.EXCUBITOR_REVISOR_BUILD_MACOS_PEER ?? null, reconcileOnly: action === 'reconcile',
      });
      return c.json(reply, reply.status === 'accepted' ? 202 : 200);
    } catch (error) {
      if ((error as NodeJS.ErrnoException).code === 'ENOENT') return c.json({ error: 'build_request_or_input_missing' }, 404);
      const code = error instanceof Error ? error.message : '';
      if (error instanceof ZodError || error instanceof SyntaxError || /^(?:invalid_build_|build_input_mismatch|build_inputs_too_large)/.test(code)) {
        return c.json({ error: 'invalid_build_exchange_files' }, 400);
      }
      return c.json({ error: 'revisor_build_exchange_failed' }, 503);
    }
  });
  return app;
}
