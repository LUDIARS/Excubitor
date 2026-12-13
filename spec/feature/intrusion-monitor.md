# Public ingress intrusion monitoring {SPEC-EX-INTRUSION-MONITOR}

2026-10-28 policy amendment: explicit `enforcement: request-filter` keeps normal JP
access available and logs access while rejecting individual suspicious requests.
See `intrusion-request-filter.md`; the global cutoff lifecycle below applies only
to the legacy/default `site-cutoff` policy. Switching policy does not reopen CF routes.

Ex owns the monitoring and containment at headquarters and AWS. Each site runs
its own guard; loss of federation must not disable local protection. Vg remains
the access-evidence format, not the decision maker. The supporting intrusion
domain protects the service-operation domain.

## Boundary and activation

An explicitly configured loopback HTTP gateway sits between cloudflared and all
public HTTP/WebSocket origins. Host-to-origin mappings are operator-owned,
never request-controlled. No management router is mounted on this listener.
An already-public Ex management origin can only be proxied through explicit,
persisted adoption of its existing Access-protected rule (see
`intrusion-origin-adoption.md`). Federation, SSH and outbound Discord remain
outside this listener. Direct public origins, alternate tunnels and non-HTTP
ingress must be inventoried and closed separately before claiming site coverage.
The gateway cannot see traffic rejected or served from cache at Cloudflare.

Configuration is absent by default: status is `unconfigured`, not `protected`.
Activation requires exact tunnel IDs/hostnames, service origins, JP country
policy, a private security Discord webhook in Vault, and confirmation that all
public routes use the gateway. Existing Access settings must be preserved.
Cloudflare IP geolocation must be enabled; headers are trusted only because the
listener is loopback-only behind the configured Tunnel, under the existing
trusted-local-process model. Missing/unknown country information is rejected,
not silently accepted as domestic. Do not use X-Forwarded-For for identity.

## Detection and containment

Before forwarding, evaluate verified country metadata, bounded request rates,
and explicit exploit-path indicators. Defaults: only JP; foreign country/Tor,
path traversal, exposed credential/config probes, and a configured request burst
trip a site-wide latch. HTTP authentication failures can also trip a bounded
per-client window. These deterministic indicators are not a claim of complete
WAF coverage or proof of intrusion. Country exceptions are explicit configuration.

Persist the incident before asynchronous work. Immediately deny new public
forwarding and terminate existing public connections. A persistence error keeps
the in-memory latch closed and is reported as an error. Restart loads the latch;
there is no automatic reopening or timeout-based recovery.

Ex then replaces every configured public hostname rule in each configured tunnel
with `http_status:503`, retaining unrelated rules, Access options and catch-all.
Read back configuration before recording containment as confirmed. Partial or
failed containment remains visible and retryable; a retry first reads current
state. Never delete DNS, tunnels, Access applications or firewall management rules.
An explicit maintenance recovery restores verified routes and clears the local
latch only after investigation; this change provides no automatic reset endpoint.

## Route foreign-country paths {#SPEC-EX-INTRUSION-FOREIGN-PATHS}

User authorization: neco, 2026-11-23: Muse reaches Concordia from outside JP, so a reviewed path
must pass the country block without opening the rest of the site.

A route may carry `foreignCountryPaths` (1-16 literal prefixes, each 2-256 characters, starting
with `/`). `/` alone, `*`, `?`, `%`, empty or dot segments and a trailing `/` are rejected by the
config schema. The detector decodes the request path exactly as the exploit-path check does and
matches on a segment boundary (`path === prefix || path.startsWith(prefix + "/")`); a malformed
escape never matches. The route must also set `foreignCountryRequiredHeaders` (1-4 lower-case
RFC 7230 token names); the schema rejects either field without the other, so no keyless foreign
exemption can be configured. Headers every client sends or Cloudflare adds (`host`, `cf-*`,
`x-forwarded-*`, `forwarded`, `user-agent`, `accept*`, `connection`, `content-*`, `cookie`,
`origin`, `referer`, `upgrade`) are rejected. The gateway checks presence only: at least one
named header with a non-blank value. The value is never compared, carried in evidence, or logged;
the origin service validates the credential. Only when both the path and a header match are
`foreign_country` and `unknown_country` skipped for that request; otherwise the request is denied
with `foreign_country` (403) as before. Tor (`T1`), invalid identity, exploit paths, request/authentication bursts, capacity
limits and any service request policy still apply. Other routes and other paths on the same route
keep the allowed-country check. A forwarded exempt request is recorded as `decision=allow` with
`reason=foreign_country_exempt` (log format unchanged otherwise).

The list lives only in `data/intrusion-config.json`, edited by a human, followed by an Excubitor
restart. Example for the Concordia playtest relay (the Tunnel already forwards only
`^/v1/instructions(/|$)` to the gateway):

```json
{ "hostname": "cc-playtest.ai-run-do.com", "service": "concordia", "origin": "http://127.0.0.1:...",
  "foreignCountryPaths": ["/v1/instructions"],
  "foreignCountryRequiredHeaders": ["x-excubitor-token", "authorization"] }
```

## Route foreign-country source ranges {#SPEC-EX-INTRUSION-FOREIGN-SOURCES}

User authorization: K.M., 2026-12-11 ("IP例外を入れて"): the Duet remote MCP
(spec/feature/remote-mcp-duet.md) is called from Anthropic's cloud, outside JP. OAuth discovery
(`/.well-known/*`) and the token exchange carry no credential header, so the header-keyed exemption
above cannot cover them.

A route may carry `foreignCountrySources`: `{ source, cidrs, paths }`.

- `source` (required): URL of the provider's published address list, kept for review.
- `cidrs`: 1-16 CIDRs, IPv4 `/16`-`/32` or IPv6 `/32`-`/128`. Broader ranges (including `0.0.0.0/0`,
  `::/0`, `10.0.0.0/8`), bare addresses and malformed values are rejected by the schema.
- `paths`: literal prefixes with the same schema and matching as `foreignCountryPaths` (`/` is rejected).

The gateway compiles the ranges once per route (Node `net.BlockList`) and, per request, checks the
`CF-Connecting-IP` address (trusted under the same loopback-behind-Tunnel model as `CF-IPCountry`;
`X-Forwarded-For` is never used). Only when the address is inside a range **and** the decoded path is
on a listed prefix are `foreign_country` and `unknown_country` skipped for that request. Tor (`T1`),
invalid identity, exploit paths, request/authentication bursts, capacity limits and service request
policy still apply; other paths on the route keep the allowed-country check. The evidence carries only
a boolean `foreignSourceMatched` and the configured prefixes, and an exempt request is logged as
`reason=foreign_country_exempt` like the header-keyed exemption. It is independent of
`foreignCountryPaths`/`foreignCountryRequiredHeaders`; either may pass a request.

Provider egress ranges are shared by all of the provider's customers, so they are not an identity:
the origin service must still authenticate every request (the remote MCP requires an OAuth bearer on
`/mcp` and client authentication on `/oauth/token`). Do not list a browser-facing path such as
`/oauth/authorize`; the owner opens it from JP behind Cloudflare Access.

Example for the remote MCP (Anthropic outbound IPv4, read from
https://platform.claude.com/docs/en/api/ip-addresses on 2026-12-11, section "Outbound IP addresses";
re-check that page before deploying and when Anthropic announces a change):

```json
{ "hostname": "<remote-mcp hostname>", "service": "excubitor-remote-mcp", "origin": "http://127.0.0.1:<catalog port>",
  "foreignCountrySources": {
    "source": "https://platform.claude.com/docs/en/api/ip-addresses",
    "cidrs": ["160.79.104.0/21", "153.61.208.0/20"],
    "paths": ["/mcp", "/.well-known/oauth-protected-resource", "/.well-known/oauth-authorization-server",
              "/oauth/token", "/oauth/revoke"] } }
```

## Evidence and reporting

Record access evidence in Vg JSONL with a structured `ctx.evt=security_access`.
Never record cookies, authorization, raw query strings, bodies or header dumps.
Discord carries incident ID, site, rule, service, timestamp, and containment state;
no full IP or request URL. Delivery failure cannot reopen ingress. Persist delivery
state and retry with bounded delay. A crash after remote delivery may duplicate a
message; the stable incident ID makes that explicit (not exactly-once delivery).

## Acceptance and rollout

Verify safe/foreign/unknown country, spoofed forwarding metadata, malformed paths,
bounded rate state, concurrent incident deduplication, restart latch, partial CF
failure/readback, Discord failure/retry, redaction, HTTP/WebSocket teardown and
unrelated-route preservation. Session tests require explicit authorization; Revisor
owns review checks. Rollout requires separate evidence for headquarters and AWS,
including preflight of origins, tunnel coverage, Access and private recovery path.
No live attack probe or production cutoff is performed merely by adding code.

## Investigation evidence (2026-10-27)

- Base: `aa0140bbbe1e2e245e2c773e675439adbdfebe76`.
- Vg DESIGN.md §2.2: service JSONL with arbitrary `ctx`; not universal access middleware.
- `src/log/file-tail.ts` currently reduces structured records to `msg`.
- `src/cf-tunnel/cloudflare-api.ts` and `route-service.ts`: existing scoped CF broker.
- Pf project `01M3CKBF6EEVVWNPPSCJYXW43R`: existing monitoring UX, no intrusion specification found.
- An context/plan for registered `excubitor`: reuse cf-tunnel, logging and notification boundaries.
- Genius query unavailable; no judgment cards were assumed.
- Live AWS peer read: `mesh_security_not_configured`; deployment unverified.
- Task creation returned `actio:aca2dcc7-27b7-4c08-8f5c-82fa88eea959`; subsequent
  content/link reads initially returned `actio_unavailable`. A later successful
  authoritative read allowed instruction-link registration and in-progress
  ownership recording. No completed status was inferred from the failed reads.
- Cloudflare reference: https://developers.cloudflare.com/fundamentals/reference/http-headers/
  and https://developers.cloudflare.com/network/ip-geolocation/ (country can be XX/T1).
