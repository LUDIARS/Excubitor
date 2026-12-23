// What the scripts with two sites of one mesh share (mesh-parity.mjs, colab-parity.mjs): a certificate, a made-up Cernere that vouches
// for both, and the settings that make the two know each other.
import { execFileSync } from 'node:child_process';
import { generateKeyPairSync } from 'node:crypto';
import { readFileSync, writeFileSync } from 'node:fs';
import { request as httpRequest } from 'node:http';
import { createServer as createHttpsServer } from 'node:https';
import { createServer as createTcpServer } from 'node:net';
import { join } from 'node:path';

const JSON_TYPE = { 'content-type': 'application/json' };
export const freePort = () => new Promise((done, fail) => {
  const server = createTcpServer();
  server.once('error', fail);
  server.listen(0, '127.0.0.1', () => { const { port } = server.address(); server.close(() => done(port)); });
});
export const git = (cwd, ...args) => execFileSync('git', ['-c', 'user.name=parity', '-c', 'user.email=parity@example.invalid', '-c', 'commit.gpgsign=false', ...args], {
  cwd, stdio: 'pipe', encoding: 'utf8', env: { ...process.env, GIT_AUTHOR_DATE: '2026-01-02T03:04:05Z', GIT_COMMITTER_DATE: '2026-01-02T03:04:05Z' },
}).trim();
export function call(port, path, { method = 'GET', headers = {}, body } = {}) {
  return new Promise((done, fail) => {
    const req = httpRequest({ host: '127.0.0.1', port, method, path, headers: { ...(body === undefined ? {} : JSON_TYPE), ...headers } }, (res) => {
      let text = '';
      res.setEncoding('utf8');
      res.on('data', (chunk) => { text += chunk; });
      res.on('end', () => {
        let data = text;
        try { data = JSON.parse(text); } catch { /* shown as it is */ }
        done({ status: res.statusCode, data, headers: res.headers });
      });
    });
    req.setTimeout(30_000, () => req.destroy(new Error(`timeout ${method} ${path}`)));
    req.on('error', fail);
    if (body !== undefined) req.write(JSON.stringify(body));
    req.end();
  });
}

export function certificates(base) {
  const openssl = (...args) => execFileSync('openssl', args, { cwd: base, stdio: 'pipe' });
  openssl('req', '-x509', '-newkey', 'ec', '-pkeyopt', 'ec_paramgen_curve:P-256', '-nodes', '-days', '2', '-subj', '/CN=parity-ca', '-keyout', 'ca.key', '-out', 'ca.pem');
  openssl('req', '-newkey', 'ec', '-pkeyopt', 'ec_paramgen_curve:P-256', '-nodes', '-subj', '/CN=parity-site', '-keyout', 'site.key', '-out', 'site.csr');
  writeFileSync(join(base, 'site.ext'), 'subjectAltName=IP:127.0.0.1\nbasicConstraints=CA:FALSE\n');
  openssl('x509', '-req', '-in', 'site.csr', '-CA', 'ca.pem', '-CAkey', 'ca.key', '-CAcreateserial', '-days', '2', '-extfile', 'site.ext', '-out', 'site.pem');
}

/** The made-up Cernere: the token holds what was asked for, and looking it up says so again. */
export function authority(base, keys) {
  const read = async (req) => { let text = ''; for await (const chunk of req) text += chunk; return JSON.parse(text); };
  return createHttpsServer({ key: readFileSync(join(base, 'site.key')), cert: readFileSync(join(base, 'site.pem')) }, async (req, res) => {
    const body = await read(req);
    const known = keys[body.client_id] && body.client_secret === `secret-${body.client_id}`;
    let answer = {};
    if (known && req.url === '/token') {
      answer = { access_token: Buffer.from(JSON.stringify({ by: body.client_id, audience: body.audience, action: body.action, resource: body.resource })).toString('base64url') };
    } else if (known && req.url === '/introspect') {
      const token = JSON.parse(Buffer.from(body.token, 'base64url').toString());
      const grant = { action: token.action, resource: token.resource, ...(token.action === 'vault' ? { keys: ['MESH_VALUE'] } : {}) };
      const now = Date.now();
      const claims = {
        kind: 'workload', sub: `${token.by}/excubitor`, aud: token.audience, iat: new Date(now - 1000).toISOString(), exp: new Date(now + (token.resource === 'service:late' ? 2_500 : 50_000)).toISOString(),
        jti: `${now}`, cnf: { public_key: keys[token.by].publicKey }, grants: [grant],
      };
      answer = body.audience === token.audience ? { active: true, claims } : { active: false };
    }
    res.writeHead(known ? 200 : 401, JSON_TYPE).end(JSON.stringify(answer));
  });
}

export const keyPair = () => generateKeyPairSync('ed25519', { publicKeyEncoding: { type: 'spki', format: 'pem' }, privateKeyEncoding: { type: 'pkcs8', format: 'pem' } });

/** The mesh settings file of the site `name`, which knows `other`. */
export const meshPolicy = (name, other, authorityPort) => ({
  version: 1,
  local: { subject: `${name}/excubitor`, clientIdEnv: 'PARITY_CLIENT', clientSecretEnv: 'PARITY_SECRET', privateKeyEnv: 'PARITY_KEY' },
  authority: { tokenUrl: `https://127.0.0.1:${authorityPort}/token`, introspectionUrl: `https://127.0.0.1:${authorityPort}/introspect` },
  peers: { [other]: { mode: 'cr-v1', subject: `${other}/excubitor`, audience: `${other}/excubitor` } },
  artifacts: {},
});

/** This process' environment without what would lead to a real Excubitor. */
export function ownEnvironment() {
  return Object.fromEntries(Object.entries(process.env)
    .filter(([variable]) => !/^(EXCUBITOR_|EX_|INFISICAL|VAULT|LUDIARS|CLOUDFLARE|DISCORD|AWS_|ARS_|DOMAIN_|.*_PROXY$|.*_proxy$)/.test(variable)));
}

export async function stop(running) {
  if (!running?.child || running.child.exitCode !== null) return;
  running.child.kill('SIGTERM');
  await new Promise((done) => { running.child.once('exit', done); setTimeout(done, 15_000).unref(); });
}
