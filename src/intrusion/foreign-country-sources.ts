import { BlockList, isIP } from 'node:net';
import { z } from 'zod';
import { foreignCountryPathsSchema, isForeignCountryExempt } from './foreign-country-exemption.js';

/**
 * Route-scoped foreign-country exemption by verified source address (SPEC-EX-INTRUSION-FOREIGN-SOURCES).
 *
 * For callers that cannot carry a credential header on every request (OAuth discovery and token
 * exchange from a provider's fixed egress ranges). A request passes the country check only when its
 * Cloudflare-reported address is inside one of the CIDRs AND its decoded path is on a listed prefix.
 * The ranges are narrow by schema (IPv4 /16 or longer, IPv6 /32 or longer); a provider's shared
 * egress is not an identity, so the origin service still authenticates every request.
 */
const IPV4_MIN_PREFIX = 16;
const IPV6_MIN_PREFIX = 32;

function parseCidr(value: string): { address: string; prefix: number; family: 'ipv4' | 'ipv6' } | null {
  const match = /^([^/]+)\/(\d{1,3})$/.exec(value);
  if (!match) return null;
  const address = match[1] ?? '';
  const prefix = Number(match[2]);
  const version = isIP(address);
  if (version === 4 && prefix >= IPV4_MIN_PREFIX && prefix <= 32) return { address, prefix, family: 'ipv4' };
  if (version === 6 && prefix >= IPV6_MIN_PREFIX && prefix <= 128) return { address, prefix, family: 'ipv6' };
  return null;
}

export const foreignCountrySourcesSchema = z.object({
  /** Provenance of the ranges (e.g. the provider's published IP page). Required so the list stays reviewable. */
  source: z.string().url().max(512),
  cidrs: z.array(z.string().max(64).refine(value => parseCidr(value) !== null,
    `CIDR must be IPv4 /${IPV4_MIN_PREFIX}-/32 or IPv6 /${IPV6_MIN_PREFIX}-/128`)).min(1).max(16),
  paths: foreignCountryPathsSchema,
}).strict();

export type ForeignCountrySources = z.infer<typeof foreignCountrySourcesSchema>;

/** Compiled once per route; `matches` is a pure lookup per request. */
export interface ForeignSourceMatcher {
  readonly paths: readonly string[];
  matches(clientIp: string): boolean;
}

export function compileForeignCountrySources(sources: ForeignCountrySources): ForeignSourceMatcher {
  const list = new BlockList();
  for (const cidr of sources.cidrs) {
    const parsed = parseCidr(cidr);
    if (!parsed) throw new Error(`invalid foreign-country source CIDR: ${cidr}`);
    list.addSubnet(parsed.address, parsed.prefix, parsed.family);
  }
  return {
    paths: sources.paths,
    matches(clientIp: string): boolean {
      const version = isIP(clientIp);
      if (version === 0) return false;
      return list.check(clientIp, version === 4 ? 'ipv4' : 'ipv6');
    },
  };
}

/** Both conditions: source address inside the ranges and decoded path on a listed prefix. */
export function isForeignSourceExempt(sourceMatched: boolean | undefined, paths: readonly string[] | undefined,
  decodedPath: string): boolean {
  return sourceMatched === true && isForeignCountryExempt(paths, decodedPath);
}
