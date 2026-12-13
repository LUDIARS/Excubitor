import { isIP } from 'node:net';
import type { IntrusionConfig } from './config.js';
import { decodeRequestPath, isForeignCountryExempt } from './foreign-country-exemption.js';
import { isForeignSourceExempt } from './foreign-country-sources.js';

export interface AccessEvidence {
  service: string;
  hostname: string;
  clientIp: string;
  country: string;
  path: string;
  method: string;
  at: number;
  requestId?: string;
  cfRay?: string | null;
  /** Route-configured literal prefixes where a non-allowed (non-Tor) country may pass. */
  foreignCountryPaths?: readonly string[];
  /** Gateway-computed presence of a route-required header; the header value itself is never carried. */
  foreignCountryHeaderPresent?: boolean;
  /** Route-configured literal prefixes for the source-range exemption (SPEC-EX-INTRUSION-FOREIGN-SOURCES). */
  foreignSourcePaths?: readonly string[];
  /** Gateway-computed: the Cloudflare-reported client address is inside the route's source ranges. */
  foreignSourceMatched?: boolean;
}
export type DetectionReason = 'foreign_country' | 'unknown_country' | 'invalid_identity' |
  'exploit_path' | 'request_burst' | 'authentication_burst' | 'capacity_exceeded' | 'evidence_failure';
interface Counter { start: number; requests: number; failures: number }
const WINDOW_MS = 60_000;
const MAX_CLIENTS = 10_000;

/** Bounded deterministic indicators; no request data is interpreted as executable rules. */
export class IntrusionDetector {
  private readonly clients = new Map<string, Counter>();
  constructor(private readonly config: IntrusionConfig) {}

  inspect(event: AccessEvidence, servicePolicy = false): DetectionReason | null {
    if (!isIP(event.clientIp)) return 'invalid_identity';
    const path = decodeRequestPath(event.path);
    const exempt = path !== null && (
      (event.foreignCountryHeaderPresent === true && isForeignCountryExempt(event.foreignCountryPaths, path)) ||
      isForeignSourceExempt(event.foreignSourceMatched, event.foreignSourcePaths, path));
    if (!/^[A-Z]{2}$/.test(event.country) || event.country === 'XX') {
      if (event.country === 'T1') return 'foreign_country'; // Tor is never exempt.
      if (!exempt) return 'unknown_country';
    } else if (!this.config.allowedCountries.includes(event.country) && !exempt) return 'foreign_country';
    if (path === null) return 'exploit_path';
    if (/(?:^|[\\/])\.\.(?:[\\/]|$)|\x00|(?:^|\/)\.(?:env(?:\.|\/|$)|git(?:\/|$))|\/(?:etc\/passwd|proc\/self\/environ)(?:\/|$)/i.test(path)) {
      return 'exploit_path';
    }
    if (servicePolicy) return null; // Country/path checks above remain mandatory; service policy owns its counters.
    const count = this.counter(event);
    if (!count) return 'capacity_exceeded';
    count.requests++;
    return count.requests >= this.config.requestsPerMinute ? 'request_burst' : null;
  }

  response(event: AccessEvidence, status: number): DetectionReason | null {
    if (status !== 401 && status !== 403) return null;
    const count = this.counter(event);
    if (!count) return 'capacity_exceeded';
    count.failures++;
    return count.failures >= this.config.authFailuresPerMinute ? 'authentication_burst' : null;
  }

  private counter(event: AccessEvidence): Counter | null {
    const key = JSON.stringify([event.service, event.clientIp]);
    let count = this.clients.get(key);
    if (count && event.at - count.start < WINDOW_MS) return count;
    if (this.clients.size >= MAX_CLIENTS) {
      for (const [ip, value] of this.clients) if (event.at - value.start >= WINDOW_MS) this.clients.delete(ip);
      if (!count && this.clients.size >= MAX_CLIENTS) return null;
    }
    count = { start: event.at, requests: 0, failures: 0 };
    this.clients.set(key, count);
    return count;
  }
}
