// native/tests/fixtures/viewer.json: what the Node viewer (src/viewer/) makes of made-up catalogs, pages and headers. native/tests/viewer_test.cpp
// compares the C++ viewer with it.  npx tsx scripts/native/make-viewer-fixtures.ts
import { writeFileSync } from 'node:fs';
import type { Catalog } from '../../src/catalog/loader.js';
import { viewerEntries, viewerTarget, type ViewerTarget } from '../../src/viewer/catalog.js';
import { upstreamHeaders, viewerHeaders } from '../../src/viewer/headers.js';
import { isCrossAppRequest } from '../../src/viewer/isolation.js';
import { parseViewerManifest } from '../../src/viewer/manifest.js';
import { rewriteCss, rewriteHtml, rewriteModules } from '../../src/viewer/rewrite.js';
import { upstreamRequestUrl, viewerUrl } from '../../src/viewer/urls.js';

const on = { enabled: true };
const services = [
  { code: 'shop', name: 'Shop', runtime: 'node', port: 9000, project_code: 'Sh', component: 'web', viewer: { ...on, entry_path: '/start?x=1' } },
  { code: 'shop-api', name: 'Shop API', runtime: 'node', port: 9001, frontend_port: 9002, project_code: 'Sh', component: 'web-api', viewer: on, ports: [{ port: 9002, role: 'again' }, { port: 9003, role: 'more' }] },
  { code: 'based', name: 'Based', runtime: 'node', port: 9100, frontend_url: 'http://localhost:9100/base/', viewer: on },
  { code: 'outside', name: 'Outside', runtime: 'node', port: 9101, frontend_url: 'https://outside.example/base/', viewer: on },
  { code: 'badurl', name: 'Bad URL', runtime: 'node', port: 9102, frontend_url: 'no url', viewer: on },
  { code: 'noport', name: 'No port', runtime: 'node', component: 'web', viewer: on },
  { code: 'probe', name: 'Probe', runtime: 'node', port: 9103, health: { type: 'http', url: 'http://x/' }, viewer: on },
  { code: 'worker', name: 'Worker', runtime: 'node', port: 9104, component: 'worker', viewer: on },
  { code: 'off', name: 'Off', runtime: 'node', port: 9105, component: 'web', disabled: true, viewer: on },
  { code: 'closed', name: 'Closed', runtime: 'node', port: 9106, component: 'web' },
  { code: 'excubitor', name: 'Ex', runtime: 'node', port: 17332, component: 'web', viewer: on },
  { code: 'ex-part', name: 'Ex part', runtime: 'node', port: 9107, component: 'web', project_code: 'EX', viewer: on },
  { code: 'actio-web', name: 'Actio', runtime: 'node', port: 9108, component: 'web', viewer: on },
  { code: 'local', name: 'Local', runtime: 'node', port: 9109, component: 'web', viewer: { ...on, loopback_required: true } },
  { code: 'glab', name: 'Glab', runtime: 'node', port: 9110, component: 'web', viewer: on },
  { code: 'needs-corpus', name: 'Needs', runtime: 'node', port: 9111, component: 'web', depends_on: ['corpus'], viewer: on },
  { code: 'env-corpus', name: 'Env', runtime: 'node', port: 9112, component: 'web', env: { CORPUS_URL: 'x' }, viewer: on },
  { code: 'pref-corpus', name: 'Pref', runtime: 'node', port: 9113, component: 'web', viewer: on },
  { code: 'app', name: 'App', runtime: 'app', port: 9114, component: 'web', viewer: on },
  { code: 'infra', name: 'Infra', runtime: 'node', port: 9115, component: 'web', tier: 'infra', viewer: on },
  { code: 'odd code', name: 'Odd', runtime: 'node', port: 9116, component: 'web', viewer: on },
];
const catalog = { services } as unknown as Catalog;
const prefs = new Map([['pref-corpus', true], ['shop', false]]);
const written = (target: ViewerTarget | null) => target && { ...target, upstream: target.upstream.href };
const targetOf = (code: string): ViewerTarget => viewerTarget(catalog, prefs, code)!;
const thrown = <T>(work: () => T): T | null => { try { return work(); } catch { return null; } };

const shop = targetOf('shop');
const references = ['/a', '/viewer/x', '#top', 'rel/x', '//localhost:9001/a', '//LOCALHOST:9000/a?b#c', 'http://localhost:9000', 'HTTP://127.0.0.1:9000/x', 'ws://[::1]:9002/socket?q', 'https://localhost:9000/x',
  'http://localhost:9003/x', 'http://other.example/x', 'http://', 'mailto:a@b', '', '/'];
const requests = ['/viewer/apps/shop/', '/viewer/apps/shop/a/../b?x=1&y=%20#z', '/viewer/apps/shop/%2e%2e/%2e%2e/etc', '/viewer/apps/shop/a%2fb', '/viewer/apps/shop/a%5Cb', '/viewer/apps/shop/a\\b', '/viewer/apps/shop//evil.example/x',
  '/viewer/apps/shopping/', '/viewer/apps/shop', '/viewer/apps/shop/日本 語?q=日'];
const based = ['/viewer/apps/based/', '/viewer/apps/based/base', '/viewer/apps/based/base/a.js', '/viewer/apps/based/based/a.js'];

const styles = ['a{background:url(/x.png)}', 'a{background:URL( "/x.png" ) no-repeat, url(\'http://localhost:9000/y\')}', 'url(data:image/png;base64,AA==)', 'url("/a b")', 'url(/a', 'url("/a\')', 'url()', 'url( /a )url(/b)', 'url(rel.png)'];
const modules = [
  'import "/a.js"; import b from \'/b.js\'; import * as c from "/c.js"; import { from, x as y } from "/d.js";',
  'import("/lazy.js").then((m) => m); foo.import("/no.js"); const s = "import \\"/no.js\\"";',
  'export { a } from "/a.js"; export * from \'//cdn.example/x.js\'; export const from = "/not.js"; export default 1;',
  '// import "/no.js"\n/* import "/no.js" */ import /* c */ "/yes.js"; `import "/no.js"`; import meta from "rel.js"; import.meta.env',
  'import x from "http://localhost:9000/x.js"; importer("/a"); $import("/a"); import   (  "/sp.js"  )',
  'export function f() { return "/x" }; import "/unterminated',
];
const pages = [
  '<!doctype html><html><head><title>t</title><link rel="stylesheet" href="/a.css"></head><body style="background:url(/b.png)"><img src=\'/i.png\' data-src="/d.png"><a href="http://localhost:9001/x">x</a><form action = "/go"></form></body></html>',
  '<p>no head</p><script src="/x.js"></script><script>var a = "<img src=\'/keep\'>";</script><script type="module">import "/m.js"; const t = "<b href=\'/k\'>";</script><script type="application/json">{"src":"/keep"}</script>',
  '<head lang="ja"><meta name="referrer" content="no-referrer"><META HTTP-EQUIV="Content-Security-Policy" CONTENT="default-src \'none\'; img-src *"><style>a{b:url(/s.png)}</style></head><!-- <img src="/comment"> --><video poster="/p.jpg" src="rel.mp4">',
  '<header><a href="/a">h</a></header><img src="/two\nlines"><img src=/bare><STYLE media="x">b{c:url("/t")}</STYLE ><script>unclosed "/x"',
  '<head><script>x</script ><script type=\'module\' src="/a">import "/b"</script></head><a><>< b="/c"><svg><use xlink:href="/s.svg#i"/></svg>',
];
const policies: Array<Record<string, string>> = [{}, { 'content-security-policy': "default-src 'self'" }, { 'content-security-policy': "script-src 'none' ; object-src 'none'", 'content-security-policy-report-only': "default-src 'none'; script-src-elem 'none' https:;;" }, { 'content-security-policy': "img-src *" }];
const html = pages.flatMap((page) => policies.map((policy) => {
  const headers = new Headers(policy);
  const text = rewriteHtml(page, shop, headers);
  const nonce = /<script nonce="([^"]+)" data-excubitor-viewer/.exec(text)![1]!;
  return { page, policy, text: text.replaceAll(nonce, 'NONCE'), headers: Object.fromEntries([...headers].map(([name, value]) => [name, value.replaceAll(nonce, 'NONCE')])) };
}));

const cookie = (code: string, name: string, value: string) => `exv_${code}.${Buffer.from(name).toString('base64url')}=${value}`;
const incoming: Array<Array<[string, string]>> = [
  [['host', 'view.example'], ['accept', 'text/html'], ['origin', 'https://view.example'], ['connection', 'keep-alive, X-Drop'], ['x-drop', '1'], ['authorization', 'Bearer x'], ['cf-ray', '1'], ['x-forwarded-for', '1.2.3.4'], ['x-real-ip', '1'], ['x-excubitor-actor', 'a'], ['forwarded', 'for=1'], ['te', 'trailers'],
    ['accept-encoding', 'gzip, br'], ['cookie', `${cookie('shop', 'sid', 'a=b')}; ${cookie('based', 'sid', 'other')}; plain=1; exv_shop.***=x; ${cookie('shop', 'bad name', 'x')}; ${cookie('shop', 'two', '2')};exv_shop.nothing`]],
  [['host', 'view.example'], ['cookie', 'plain=1'], ['content-type', 'application/json'], ['content-length', '3']],
];
const answers: Array<Array<[string, string]>> = [
  [['content-type', 'text/html'], ['location', '/login?x=1'], ['set-cookie', 'sid=a=b; Path=/; HttpOnly; Domain=x.example; SameSite=Lax'], ['set-cookie', 'two=2;path=/api;Secure'], ['set-cookie', 'three=3; Path=rel'], ['set-cookie', '=none'], ['set-cookie', 'bare'], ['set-cookie', 'four=; Max-Age=0'],
    ['clear-site-data', '"*"'], ['alt-svc', 'h3'], ['service-worker-allowed', '/'], ['cache-control', 'public'], ['referrer-policy', 'no-referrer'], ['connection', 'x-gone'], ['x-gone', '1'], ['x-stays', '1'], ['keep-alive', 'timeout=5']],
  [['location', 'http://127.0.0.1:9000/x'], ['content-type', 'image/png']],
  [['location', 'https://login.example/']],
];
const crossing: Array<Record<string, string>> = [{}, { 'sec-fetch-site': 'none' }, { 'sec-fetch-site': 'cross-site' }];
for (const mode of ['cors', 'navigate', 'websocket']) {
  for (const referer of [undefined, 'https://view.example/viewer/apps/shop', 'https://view.example/viewer/apps/shop/a', 'https://view.example/viewer/apps/shop-api/', 'https://view.example/viewer/apps/shopping/', 'https://view.example/viewer/apps/based/', 'https://view.example/viewer/',
    'https://view.example/viewer/apps/excubitor/x', 'no url']) crossing.push({ 'sec-fetch-site': 'same-origin', 'sec-fetch-mode': mode, ...(referer ? { referer } : {}) });
}

const manifest = { version: 1, expiresAt: 2000, entries: [{ code: 'example', name: 'E', href: '/viewer/apps/example/', excludedReason: null }], targets: [{ code: 'example', prefix: '/viewer/apps/example', upstream: 'http://127.0.0.1:9000/', origins: { 'http://localhost:9000': '/viewer/apps/example', 'ws://[::1]:9000': '/viewer/apps/example' } }] };
const component = { code: 'example', name: 'E', component: null, runtime: 'node', state: 'running', port: 9000, git: { branch: 'main', hash: null, dirty: false }, package_version: null, monitor_only: false, host: null, last_seen_at: 1, docker_id: null, health_ok: true, health_checked_at: null, env: { SECRET: 'dropped' } };
const monitor = { projects: [{ project_code: 'P', project_name: 'P', components: [component] }] };
const [entry, target] = [manifest.entries[0]!, manifest.targets[0]!];
const monitorEntry = { code: 'excubitor', name: 'Ex', href: '/viewer/apps/excubitor/', excludedReason: null };
const documents: unknown[] = [manifest, { ...manifest, monitor }, { ...manifest, monitor, entries: [entry, monitorEntry] }, { ...manifest, entries: [entry, monitorEntry] }, { ...manifest, expiresAt: 1000 }, { ...manifest, env: {} }, { ...manifest, version: 2 }, { ...manifest, entries: [] }, { ...manifest, entries: [entry, entry] },
  { ...manifest, targets: [] }, { ...manifest, entries: [{ ...entry, href: '/viewer/apps/example/../../assets/x' }] }, { ...manifest, entries: [{ ...entry, href: '/viewer/apps/example/a b' }] }, { ...manifest, entries: [{ ...entry, excludedReason: 'x' }] },
  ...['http://example.com:9000/', 'https://127.0.0.1:9000/', 'http://127.0.0.1/', 'http://a@127.0.0.1:9000/', 'http://127.0.0.1:9000/?x', 'http://127.0.0.1:9000/base/', 'x'].map((upstream) => ({ ...manifest, targets: [{ ...target, upstream }] })),
  { ...manifest, targets: [{ ...target, prefix: '/api' }] },
  ...['https://localhost:9000', 'http://localhost:9000/', 'http://localhost', 'http://example.com:9000'].map((origin) => ({ ...manifest, targets: [{ ...target, origins: { [origin]: '/viewer/apps/example' } }] })),
  { ...manifest, targets: [{ ...target, origins: { 'http://localhost:9000': '/viewer/apps/other' } }] }, { ...manifest, monitor: { projects: [{ ...monitor.projects[0]!, components: [{ ...component, state: null }] }] } }, null, 'x'];

writeFileSync('native/tests/fixtures/viewer.json', `${JSON.stringify({
  services, prefs: Object.fromEntries(prefs),
  entries: viewerEntries(catalog, prefs), targets: Object.fromEntries(services.map(({ code }) => [code, written(viewerTarget(catalog, prefs, code))])),
  references: references.map((value) => [value, viewerUrl(value, shop)]),
  requests: [...requests.map((path) => ['shop', path] as const), ...based.map((path) => ['based', path] as const)].map(([code, path]) => {
    const url = thrown(() => upstreamRequestUrl(`http://viewer.invalid${path}`, targetOf(code)));
    return [code, path, url && url.pathname + url.search];
  }),
  styles: styles.map((text) => [text, rewriteCss(text, shop)]), modules: modules.map((text) => [text, rewriteModules(text, shop)]), html,
  incoming: incoming.flatMap((fields) => [true, false].map((forwardCookies) => ({ fields, cookies: forwardCookies, sent: [...upstreamHeaders(new Headers(fields), shop, { forwardCookies })].map(([name, value]) => `${name}: ${value}`).sort() }))),
  answers: answers.map((fields) => ({ fields, given: [...viewerHeaders(new Headers(fields), shop)].map(([name, value]) => `${name}: ${value}`).sort() })),
  crossing: crossing.map((fields) => ({ fields, cross: isCrossAppRequest(new Headers(fields), shop) })),
  manifests: documents.map((document) => ({ document, read: thrown(() => parseViewerManifest(JSON.stringify(document), 1000)) })),
}, null, 1)}\n`);
