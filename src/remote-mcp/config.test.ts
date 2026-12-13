import { describe, expect, it } from 'vitest';

import { parseRemoteMcpSection } from './config.js';

const BASE = { public_base_url: 'https://mcp.example.com', client_id: 'duet-claude-ai' };
const AUD = 'b'.repeat(64);
const SERVICE_CONFIG = JSON.stringify({ cloudflareAccess: { teamDomain: 'team.cloudflareaccess.com', audience: AUD } });

describe('parseRemoteMcpSection', () => {
  it('fills emails and Access from env when the YAML omits them', () => {
    const section = parseRemoteMcpSection(BASE, {
      EXCUBITOR_REMOTE_MCP_ALLOWED_EMAILS: 'Owner@example.com, second@example.com',
      EXCUBITOR_SERVICE_CONFIG_JSON: SERVICE_CONFIG,
    });
    expect(section.allowed_emails).toEqual(['Owner@example.com', 'second@example.com']);
    expect(section.access).toEqual({ team_domain: 'team.cloudflareaccess.com', audience: AUD });
  });

  it('prefers the YAML values over env', () => {
    const section = parseRemoteMcpSection({
      ...BASE,
      allowed_emails: ['yaml@example.com'],
      access: { team_domain: 'other.cloudflareaccess.com', audience: 'c'.repeat(64) },
    }, { EXCUBITOR_REMOTE_MCP_ALLOWED_EMAILS: 'env@example.com', EXCUBITOR_SERVICE_CONFIG_JSON: SERVICE_CONFIG });
    expect(section.allowed_emails).toEqual(['yaml@example.com']);
    expect(section.access.team_domain).toBe('other.cloudflareaccess.com');
  });

  it('refuses to start without emails or Access', () => {
    expect(() => parseRemoteMcpSection(BASE, { EXCUBITOR_SERVICE_CONFIG_JSON: SERVICE_CONFIG })).toThrow(/allowed emails/);
    expect(() => parseRemoteMcpSection(BASE, { EXCUBITOR_REMOTE_MCP_ALLOWED_EMAILS: 'a@example.com' })).toThrow(/Cloudflare Access/);
    expect(() => parseRemoteMcpSection(BASE, {
      EXCUBITOR_REMOTE_MCP_ALLOWED_EMAILS: 'not-an-email',
      EXCUBITOR_SERVICE_CONFIG_JSON: SERVICE_CONFIG,
    })).toThrow(/1-4 comma separated/);
  });

  it('accepts "*" in allowed_services', () => {
    const env = { EXCUBITOR_REMOTE_MCP_ALLOWED_EMAILS: 'a@example.com', EXCUBITOR_SERVICE_CONFIG_JSON: SERVICE_CONFIG };
    expect(parseRemoteMcpSection({ ...BASE, allowed_services: { '*': ['start'] } }, env).allowed_services).toEqual({ '*': ['start'] });
  });
});
