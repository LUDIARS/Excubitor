/**
 * `/mcp` (Streamable HTTP, stateless)。bearer token を確かめてから、その主体の MCP サーバを組み立てる。
 *
 * - token が無い・無効・別の resource 宛て → 401 + `WWW-Authenticate: Bearer resource_metadata="..."`
 * - `Origin` 付き (= ブラウザ由来) の要求は拒否する。claude.ai はサーバ間で呼ぶので Origin を付けない。
 * - token を query string では受けない。
 *
 * @implements SPEC-EX-REMOTE-MCP-DUET
 */

import type { IncomingMessage, ServerResponse } from 'node:http';
import { StreamableHTTPServerTransport } from '@modelcontextprotocol/sdk/server/streamableHttp.js';
import { RESPONSE_ALREADY_SENT } from '@hono/node-server/utils/response';
import { Hono, type Context } from 'hono';
import { bodyLimit } from 'hono/body-limit';

import type { AuditSink } from './audit-log.js';
import { resourceUrl, type RemoteMcpSection } from './config.js';
import { wwwAuthenticate } from './oauth-metadata.js';
import type { TokenStore } from './token-store.js';
import { buildRemoteMcpServer, type ToolDeps } from './tools.js';

type NodeBindings = { incoming: IncomingMessage; outgoing: ServerResponse };

export interface McpRouteDeps {
  config: Pick<RemoteMcpSection, 'public_base_url'>;
  store: TokenStore;
  audit: AuditSink;
  tools: ToolDeps;
  /** 1 要求の本文の上限 (バイト)。 */
  maxBodyBytes: number;
}

function jsonRpcError(c: Context, status: 401 | 403 | 405 | 503, message: string, headers: Record<string, string> = {}) {
  return c.json({ jsonrpc: '2.0', error: { code: -32000, message }, id: null }, status, headers);
}

function bearerToken(header: string | undefined): string | null {
  if (!header) return null;
  const match = /^Bearer\s+(\S+)$/i.exec(header.trim());
  return match?.[1] ?? null;
}

export function buildMcpRoute(deps: McpRouteDeps): Hono {
  const app = new Hono();
  const expectedResource = resourceUrl(deps.config);

  app.post('/mcp', bodyLimit({
    maxSize: deps.maxBodyBytes,
    onError: (c) => c.json({ jsonrpc: '2.0', error: { code: -32000, message: 'request body too large' }, id: null }, 413),
  }), async (c) => {
    if (c.req.header('origin')) return jsonRpcError(c, 403, 'browser origins are not accepted');
    if (deps.store.isDisabled()) return jsonRpcError(c, 503, 'remote MCP is disabled');
    const token = bearerToken(c.req.header('authorization'));
    if (!token) {
      return jsonRpcError(c, 401, 'authorization required', { 'www-authenticate': wwwAuthenticate(deps.config) });
    }
    const info = deps.store.verifyAccessToken(token);
    if (!info || info.resource !== expectedResource) {
      deps.audit.record({ event: 'mcp.auth', outcome: 'denied', reason: info ? 'wrong_audience' : 'invalid_token' });
      return jsonRpcError(c, 401, 'invalid token', { 'www-authenticate': wwwAuthenticate(deps.config, 'invalid_token') });
    }

    const { incoming, outgoing } = c.env as unknown as NodeBindings;
    const server = buildRemoteMcpServer(deps.tools, { subject: info.subject, scopes: info.scopes });
    const transport = new StreamableHTTPServerTransport({ sessionIdGenerator: undefined });
    outgoing.on('close', () => {
      void transport.close();
      void server.close();
    });
    try {
      await server.connect(transport);
      const body = await c.req.json().catch(() => undefined);
      await transport.handleRequest(incoming, outgoing, body);
    } catch (err) {
      deps.audit.record({ event: 'mcp.request', subject: info.subject, outcome: 'error', reason: (err as Error).message });
      if (!outgoing.headersSent) {
        outgoing.writeHead(500, { 'content-type': 'application/json' }).end(JSON.stringify({
          jsonrpc: '2.0', error: { code: -32603, message: 'internal server error' }, id: null,
        }));
      }
    }
    return RESPONSE_ALREADY_SENT;
  });

  // stateless: SSE の常駐ストリームとセッション終了は持たない。
  const notAllowed = (c: Context) => jsonRpcError(c, 405, 'method not allowed (stateless MCP: POST only)', { allow: 'POST' });
  app.get('/mcp', notAllowed);
  app.delete('/mcp', notAllowed);

  return app;
}
