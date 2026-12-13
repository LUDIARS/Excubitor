import { createServer, request, type Server } from 'node:http';
import { describe, it, expect, vi } from 'vitest';
import { intrusionConfigSchema } from './config.js';
import { IntrusionDetector } from './detection.js';
import { compileForeignCountrySources, foreignCountrySourcesSchema } from './foreign-country-sources.js';
import { startIntrusionGateway } from './gateway.js';
import { RequestFilter } from './request-filter.js';
import { config, event } from './test-fixtures.js';

const SOURCE = 'https://platform.claude.com/docs/en/api/ip-addresses';
const sources = { source: SOURCE, cidrs: ['160.79.104.0/21', '153.61.208.0/20'], paths: ['/mcp', '/.well-known', '/oauth/token'] };

async function listen(server: Server): Promise<number> {
  await new Promise<void>(resolve => server.listen(0, '127.0.0.1', resolve));
  const address = server.address();
  if (!address || typeof address === 'string') throw new Error('port expected');
  return address.port;
}

describe('foreign-country source ranges (SPEC-EX-INTRUSION-FOREIGN-SOURCES)', () => {
  it('accepts narrow ranges with provenance and rejects broad, malformed or sourceless lists', () => {
    expect(foreignCountrySourcesSchema.safeParse(sources).success).toBe(true);
    expect(foreignCountrySourcesSchema.safeParse({ ...sources, cidrs: ['2607:6bc0::/48'] }).success).toBe(true);
    for (const cidrs of [['0.0.0.0/0'], ['10.0.0.0/8'], ['::/0'], ['2607::/16'], ['160.79.104.0'], ['999.1.1.1/24'], []]) {
      expect(foreignCountrySourcesSchema.safeParse({ ...sources, cidrs }).success).toBe(false);
    }
    expect(foreignCountrySourcesSchema.safeParse({ ...sources, paths: ['/'] }).success).toBe(false);
    expect(foreignCountrySourcesSchema.safeParse({ cidrs: sources.cidrs, paths: sources.paths }).success).toBe(false);
    expect(foreignCountrySourcesSchema.safeParse({ ...sources, extra: 1 }).success).toBe(false);
  });

  it('matches addresses inside the ranges only', () => {
    const matcher = compileForeignCountrySources(sources);
    expect(matcher.matches('160.79.104.1')).toBe(true);
    expect(matcher.matches('160.79.111.255')).toBe(true);
    expect(matcher.matches('160.79.112.0')).toBe(false);
    expect(matcher.matches('153.61.223.10')).toBe(true);
    expect(matcher.matches('153.61.224.1')).toBe(false);
    expect(matcher.matches('203.0.113.1')).toBe(false);
    expect(matcher.matches('not-an-ip')).toBe(false);
    expect(matcher.matches('2607:6bc0::1')).toBe(false);
  });

  it('exempts the country check only when both the source and the path match; Tor and exploit checks stay', () => {
    const detector = new IntrusionDetector(config);
    const from = { ...event, country: 'US', foreignSourcePaths: sources.paths, foreignSourceMatched: true };
    expect(detector.inspect({ ...from, path: '/mcp' })).toBeNull();
    expect(detector.inspect({ ...from, path: '/.well-known/oauth-protected-resource/mcp' })).toBeNull();
    expect(detector.inspect({ ...from, country: 'XX', path: '/oauth/token' })).toBeNull();
    expect(detector.inspect({ ...from, path: '/oauth/authorize' })).toBe('foreign_country');
    expect(detector.inspect({ ...from, path: '/mcp', foreignSourceMatched: false })).toBe('foreign_country');
    expect(detector.inspect({ ...from, path: '/mcp', country: 'T1' })).toBe('foreign_country');
    expect(detector.inspect({ ...from, path: '/mcp/%2e%2e/.env' })).toBe('exploit_path');
  });

  it('is part of the route schema', () => {
    const base = { site: 'hq', routes: [{ hostname: 'mcp.example.com', service: 'excubitor-remote-mcp', origin: 'http://127.0.0.1:8080', foreignCountrySources: sources }],
      tunnels: [{ id: 'a4e50a50-1a8e-4ca0-a4bc-b394e95f1271', hostnames: ['mcp.example.com'] }] };
    expect(intrusionConfigSchema.safeParse(base).success).toBe(true);
    const broad = { ...base, routes: [{ ...base.routes[0]!, foreignCountrySources: { ...sources, cidrs: ['0.0.0.0/0'] } }] };
    expect(intrusionConfigSchema.safeParse(broad).success).toBe(false);
  });

  it('forwards a foreign request through the gateway only from the ranges and on the listed paths', async () => {
    const origin = createServer((_incoming, response) => response.end('ok'));
    const originPort = await listen(origin);
    const reservation = createServer();
    const port = await listen(reservation);
    await new Promise<void>(resolve => reservation.close(() => resolve()));
    const localConfig = { ...config, enforcement: 'request-filter' as const, routes: [{ ...config.routes[0]!,
      origin: `http://127.0.0.1:${originPort}`, foreignCountrySources: sources }] };
    const evidence = vi.fn();
    const filter = new RequestFilter(localConfig, { evidence, notifyDenied: vi.fn().mockResolvedValue(undefined), warn: vi.fn(), now: Date.now });
    const gateway = await startIntrusionGateway(localConfig, port, filter);
    const status = (path: string, country: string, ip: string) => new Promise<number>((resolve, reject) => {
      const req = request(`http://127.0.0.1:${port}${path}`, { headers: { host: 'app.example.com', 'cf-ipcountry': country, 'cf-connecting-ip': ip } }, res => {
        res.resume(); res.on('end', () => resolve(res.statusCode ?? 0));
      }); req.on('error', reject); req.end();
    });
    try {
      expect(await status('/mcp', 'US', '160.79.104.20')).toBe(200);
      expect(await status('/.well-known/oauth-authorization-server', 'US', '153.61.208.9')).toBe(200);
      expect(await status('/mcp', 'US', '203.0.113.1')).toBe(403);
      expect(await status('/oauth/authorize', 'US', '160.79.104.20')).toBe(403);
      expect(await status('/oauth/authorize', 'JP', '203.0.113.1')).toBe(200);
      await vi.waitFor(() => expect(evidence).toHaveBeenCalledWith(expect.objectContaining({ country: 'US', path: '/mcp' }), 200,
        { source: 'upstream', action: 'allow', reason: 'foreign_country_exempt' }));
    } finally {
      await gateway.close();
      await filter.stop();
      await new Promise<void>(resolve => origin.close(() => resolve()));
    }
  });
});
