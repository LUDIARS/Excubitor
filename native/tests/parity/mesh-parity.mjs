#!/usr/bin/env node
// Stage-5g parity: excubitor-backend and the Node backend as two sites of one mesh (spec/plan/native-migration.md).
//
//   npm run build && node native/tests/parity/mesh-parity.mjs [--native <excubitor-backend>] [--keep]
//
// Two made-up checkouts in the temp directory: "exe" runs excubitor-backend, "node" the Node backend alone. Each
// knows the other, has an Ed25519 key of its own, and a made-up Cernere here vouches for both. They talk over
// HTTPS with a certificate made here, as two real sites do: health, operations (with the asking site's git bundle, and
// one that waits longer than its token lives) and Vault values, both ways, and with the other site gone.
// Nothing of this machine's Excubitor is read or written. Linux and macOS only (Windows trusts its own store).
import { execFileSync, spawn } from 'node:child_process';
import { createHash, generateKeyPairSync } from 'node:crypto';
import { cpSync, mkdirSync, mkdtempSync, readFileSync, rmSync, symlinkSync, writeFileSync } from 'node:fs';
import { request as httpRequest } from 'node:http';
import { createServer as createHttpsServer } from 'node:https';
import { createServer as createTcpServer } from 'node:net';
import { tmpdir } from 'node:os';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';
import { parseArgs } from 'node:util';

if (process.platform === 'win32') {
  console.log('mesh parity: not run on Windows (the made-up certificate would have to go into the machine store)');
  process.exit(0);
}
const repo = resolve(dirname(fileURLToPath(import.meta.url)), '..', '..', '..');
const { values } = parseArgs({
  options: { native: { type: 'string', default: join(repo, 'build-native', 'excubitor-backend') }, keep: { type: 'boolean', default: false } },
});
const base = mkdtempSync(join(tmpdir(), 'ex-mesh-parity-'));
const JSON_TYPE = { 'content-type': 'application/json' };
const freePort = () => new Promise((done, fail) => {
  const server = createTcpServer();
  server.once('error', fail);
  server.listen(0, '127.0.0.1', () => { const { port } = server.address(); server.close(() => done(port)); });
});
const git = (cwd, ...args) => execFileSync('git', ['-c', 'user.name=parity', '-c', 'user.email=parity@example.invalid', '-c', 'commit.gpgsign=false', ...args], {
  cwd, stdio: 'pipe', encoding: 'utf8', env: { ...process.env, GIT_AUTHOR_DATE: '2026-01-02T03:04:05Z', GIT_COMMITTER_DATE: '2026-01-02T03:04:05Z' },
}).trim();
function commit(dir, files) {
  for (const [file, text] of Object.entries(files)) {
    mkdirSync(dirname(join(dir, file)), { recursive: true });
    writeFileSync(join(dir, file), text);
  }
  git(dir, 'add', '-A');
  git(dir, 'commit', '-q', '-m', 'change');
}
const openssl = (...args) => execFileSync('openssl', args, { cwd: base, stdio: 'pipe' });

function call(port, path, { method = 'GET', headers = {}, body } = {}) {
  return new Promise((done, fail) => {
    const req = httpRequest({ host: '127.0.0.1', port, method, path, headers: { ...(body === undefined ? {} : JSON_TYPE), ...headers } }, (res) => {
      let text = '';
      res.setEncoding('utf8');
      res.on('data', (chunk) => { text += chunk; });
      res.on('end', () => {
        let data = text;
        try { data = JSON.parse(text); } catch { /* shown as it is */ }
        done({ status: res.statusCode, data });
      });
    });
    req.setTimeout(30_000, () => req.destroy(new Error(`timeout ${method} ${path}`)));
    req.on('error', fail);
    if (body !== undefined) req.write(JSON.stringify(body));
    req.end();
  });
}

function certificates() {
  openssl('req', '-x509', '-newkey', 'ec', '-pkeyopt', 'ec_paramgen_curve:P-256', '-nodes', '-days', '2', '-subj', '/CN=parity-ca', '-keyout', 'ca.key', '-out', 'ca.pem');
  openssl('req', '-newkey', 'ec', '-pkeyopt', 'ec_paramgen_curve:P-256', '-nodes', '-subj', '/CN=parity-site', '-keyout', 'site.key', '-out', 'site.csr');
  writeFileSync(join(base, 'site.ext'), 'subjectAltName=IP:127.0.0.1\nbasicConstraints=CA:FALSE\n');
  openssl('x509', '-req', '-in', 'site.csr', '-CA', 'ca.pem', '-CAkey', 'ca.key', '-CAcreateserial', '-days', '2', '-extfile', 'site.ext', '-out', 'site.pem');
}

/** The made-up Cernere: the token holds what was asked for, and looking it up says so again. */
function authority(keys) {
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

/** A checkout with one service of its own, and the settings of a site. */
function site(name, other, { port, meshPort, authorityPort, key }) {
  const root = join(base, name, 'Excubitor');
  const home = join(base, name, 'home');
  const service = join(base, name, 'Alpha');
  for (const dir of [root, home, service]) mkdirSync(dir, { recursive: true });
  for (const part of ['dist', 'node_modules']) symlinkSync(join(repo, part), join(root, part), 'junction');
  cpSync(join(repo, 'package.json'), join(root, 'package.json'));
  writeFileSync(join(root, 'excubitor.config.yaml'), 'project_versions:\n  excubitor:\n    major: 1\n    minor: 4\n');
  writeFileSync(join(service, 'excubitor.catalog.yaml'), ['alpha', 'beta'].map((code) =>
    `  - code: ${code}\n    name: ${code}\n    runtime: node\n    repo: LUDIARS/Alpha\n    cwd: \${ARS_ROOT}/Alpha\n    command: node server.js\n    autostart: false\n`).join('').replace(/^/, 'services:\n'));
  git(service, 'init', '-q');
  git(service, 'remote', 'add', 'origin', 'https://github.com/LUDIARS/Alpha.git');
  const entry = (code, repo, more = '') => `  - code: ${code}\n    name: ${code}\n    runtime: node\n    repo: LUDIARS/${repo}\n    cwd: \${ARS_ROOT}/${repo}\n    command: node server.js\n    autostart: false\n${more}`;
  const checkout = (repo, files) => {
    const dir = join(base, name, repo);
    mkdirSync(dir, { recursive: true });
    git(dir, 'init', '-q', '-b', 'main');
    git(dir, 'remote', 'add', 'origin', `https://github.com/LUDIARS/${repo}.git`);
    commit(dir, files);
    return dir;
  };
  // Both have the same first commit of both; each is one ahead in its own.
  const shared = Object.fromEntries(['exe', 'node'].map((owner) => [owner, checkout(`Shared-${owner}`, { 'excubitor.catalog.yaml': `services:\n${entry(`shared-${owner}`, `Shared-${owner}`)}` })]));
  commit(shared[name], { 'new.txt': 'from here' });
  // Only here: the other site gets it from this one.
  checkout(`Gift-${name}`, {
    'excubitor.catalog.yaml': `services:\n${entry(`gift-${name}`, `Gift-${name}`)}`, 'scripts/setup.mjs': '',
    'excubitor.bootstrap.json': JSON.stringify({ version: 1, service: `gift-${name}`, setup: 'scripts/setup.mjs', data: { export: 'scripts/setup.mjs', import: 'scripts/setup.mjs' } }),
  });
  checkout('Queue', { 'excubitor.catalog.yaml': `services:\n${entry('slow', 'Queue', '    build_command: sleep 4\n')}${entry('late', 'Queue')}` });
  const policy = {
    version: 1,
    local: { subject: `${name}/excubitor`, clientIdEnv: 'PARITY_CLIENT', clientSecretEnv: 'PARITY_SECRET', privateKeyEnv: 'PARITY_KEY' },
    authority: { tokenUrl: `https://127.0.0.1:${authorityPort}/token`, introspectionUrl: `https://127.0.0.1:${authorityPort}/introspect` },
    peers: { [other]: { mode: 'cr-v1', subject: `${other}/excubitor`, audience: `${other}/excubitor` } },
    artifacts: {},
  };
  const writePolicy = () => writeFileSync(join(home, 'mesh.json'), JSON.stringify(policy));
  writePolicy();
  const env = {};
  for (const [variable, value] of Object.entries(process.env)) {
    if (!/^(EXCUBITOR_|EX_|INFISICAL|VAULT|LUDIARS|CLOUDFLARE|DISCORD|AWS_|ARS_|DOMAIN_|.*_PROXY$|.*_proxy$)/.test(variable)) env[variable] = value;
  }
  Object.assign(env, {
    HOME: home, XDG_CONFIG_HOME: join(home, '.config'), APPDATA: join(home, 'AppData'),
    EXCUBITOR_PORT: String(port), EXCUBITOR_ARS_ROOT: join(base, name), EXCUBITOR_CONFIG_PATH: join(home, 'config.enc'), EXCUBITOR_NODE_NAME: `site ${name}`,
    EXCUBITOR_STARTUP_NPM_CHECK: '0', EXCUBITOR_INSTANCE_TOKEN: 'parity',
    EXCUBITOR_UPDATE_SOURCE: 'mesh', EXCUBITOR_CONTROL_ENDPOINT: join(base, name, 'control.sock'),
    EXCUBITOR_MESH_SECURITY_FILE: join(home, 'mesh.json'), EXCUBITOR_FEDERATION_LISTEN: `127.0.0.1:${meshPort}`,
    EXCUBITOR_FEDERATION_TLS_CERT_FILE: join(base, 'site.pem'), EXCUBITOR_FEDERATION_TLS_KEY_FILE: join(base, 'site.key'),
    PARITY_CLIENT: name, PARITY_SECRET: `secret-${name}`, PARITY_KEY: key.privateKey,
    NODE_EXTRA_CA_CERTS: join(base, 'ca.pem'), SSL_CERT_FILE: join(base, 'ca.pem'),
  });
  const running = { name, port, output: '', child: null, folder: join(base, name) };
  running.approve = (repo, digest) => { policy.artifacts[repo] = digest; writePolicy(); };
  running.start = (command, args) => {
    running.child = spawn(command, args, { cwd: root, env, stdio: ['ignore', 'pipe', 'pipe'] });
    for (const stream of [running.child.stdout, running.child.stderr]) stream.on('data', (chunk) => { running.output += chunk; });
  };
  running.token = () => readFileSync(join(home, 'AppData', 'Excubitor', 'secret-agent.token'), 'utf8').trim();
  return running;
}

async function stop(running) {
  if (!running?.child || running.child.exitCode !== null) return;
  running.child.kill('SIGTERM');
  await new Promise((done) => { running.child.once('exit', done); setTimeout(done, 15_000).unref(); });
}

let failed = 0;
function check(name, actual, expected) {
  const same = JSON.stringify(actual) === JSON.stringify(expected);
  if (!same) failed += 1;
  console.log(`${same ? 'ok' : 'NG'}  ${name}${same ? '' : `\n      is     ${JSON.stringify(actual)?.slice(0, 600)}\n      wanted ${JSON.stringify(expected)}`}`);
}

let sites = [];
let cernere = null;
try {
  certificates();
  const pair = () => generateKeyPairSync('ed25519', { publicKeyEncoding: { type: 'spki', format: 'pem' }, privateKeyEncoding: { type: 'pkcs8', format: 'pem' } });
  const keys = { exe: pair(), node: pair() };
  cernere = authority(keys);
  await new Promise((done) => cernere.listen(0, '127.0.0.1', done));
  const authorityPort = cernere.address().port;
  const ports = { exe: [await freePort(), await freePort()], node: [await freePort(), await freePort()] };
  const make = (name, other) => site(name, other, { port: ports[name][0], meshPort: ports[name][1], authorityPort, key: keys[name] });
  const [exe, node] = [make('exe', 'node'), make('node', 'exe')];
  sites = [exe, node];
  exe.start(resolve(values.native), ['--safe', `--node=${process.execPath}`]);
  node.start(process.execPath, [join(base, 'node', 'Excubitor', 'dist', 'server.js'), '--safe']);
  const deadline = Date.now() + 45_000;
  for (const running of sites) {
    for (;;) {
      if (running.child.exitCode !== null || Date.now() > deadline) throw new Error(`${running.name} did not become ready`);
      const [health, self] = await Promise.all(['/health', '/api/v1/federation/self'].map((path) => call(running.port, path).catch(() => null)));
      if (health?.status === 200 && self?.data?.listener?.listening?.length === 1) break;
      await new Promise((done) => setTimeout(done, 200));
    }
  }

  const { default: Database } = await import(join(repo, 'node_modules', 'better-sqlite3', 'lib', 'index.js'));
  for (const [running, other] of [[exe, node], [node, exe]]) {
    // The id in the policy file is chosen beforehand; the API makes its own.
    const db = new Database(join(base, running.name, 'Excubitor', 'data', 'excubitor.sqlite'));
    db.prepare('INSERT INTO remote_peers (id, name, base_url, token) VALUES (?, ?, ?, ?)').run(other.name, `peer ${other.name}`, `https://127.0.0.1:${ports[other.name][1]}`, 'unused');
    db.close();
    await call(running.port, '/api/v1/peers');  // also refreshes what requests are checked against
  }

  for (const [running, other] of [[exe, node], [node, exe]]) {
    const way = `${running.name} asks ${other.name}`;
    const test = await call(running.port, `/api/v1/peers/${other.name}/test`, { method: 'POST', body: {} });
    check(`${way}: health`, { ...test.data, latency_ms: 0 }, { ok: true, status: 200, link: 'up', latency_ms: 0, error: null, node: `site ${other.name}` });

    const operation = { target: { kind: 'service', code: 'alpha' }, action: 'restart' };
    const accepted = await call(running.port, `/api/v1/peers/${other.name}/operations`, { method: 'POST', body: operation });
    check(`${way}: operation`, [accepted.status, accepted.data.operation?.requested_by, accepted.data.operation?.action], [202, `${running.name}/excubitor`, 'restart']);
    const read = await call(running.port, `/api/v1/peers/${other.name}/operations/${accepted.data.operation?.id}`);
    check(`${way}: its state`, [read.status, read.data.operation?.id], [200, accepted.data.operation?.id]);
    const none = await call(running.port, `/api/v1/peers/${other.name}/operations/none`);
    check(`${way}: no such operation`, [none.status, none.data.error], [404, 'HTTP 404 not_found']);

    await call(other.port, '/api/v1/vault/entries/MESH_VALUE', { method: 'PUT', body: { value: `値 of ${other.name}` } });
    await call(other.port, '/api/v1/vault/entries/NOT_GRANTED', { method: 'PUT', body: { value: 'kept' } });
    const code = running === exe ? 'alpha' : 'beta';
    await call(other.port, `/api/v1/vault/bindings/${code}`, { method: 'PUT', body: { names: ['MESH_VALUE', 'NOT_GRANTED'] } });
    const source = await call(running.port, '/api/v1/vault/source', { method: 'PUT', body: { peer_id: other.name } });
    check(`${way}: chosen as the source`, source.status, 200);
    const resolved = () => call(running.port, '/api/v1/secrets/resolve', { method: 'POST', body: { service: code }, headers: { authorization: `Bearer ${running.token()}` } });
    check(`${way}: values`, (await resolved()).data.secrets, { MESH_VALUE: `値 of ${other.name}` });
    running.resolved = resolved;
  }
  // What the asked site did, as it says itself: the exe and Node must tell the same story.
  const stories = {};
  for (const [running, other] of [[exe, node], [node, exe]]) {
    const story = stories[other.name] = [];
    const send = async (code, action, more = {}) => {
      const { status, data } = await call(running.port, `/api/v1/peers/${other.name}/operations`, { method: 'POST', body: { target: { kind: 'service', code }, action, ...more } });
      return data.operation ? data.operation.id : { status, data };
    };
    const tell = async (id) => {
      if (typeof id !== 'string') return JSON.stringify(id);
      for (const until = Date.now() + 30_000; Date.now() < until;) {
        const { data } = await call(running.port, `/api/v1/peers/${other.name}/operations/${id}`);
        if (data.operation && !['queued', 'running'].includes(data.operation.status)) return data.operation;
        await new Promise((done) => setTimeout(done, 200));
      }
      throw new Error(`${other.name} did not finish`);
    };
    const ask = async (...request) => { story.push(await tell(await send(...request))); return story.at(-1); };
    const repo = `LUDIARS/Shared-${running.name}`;
    const unapproved = await ask(`shared-${running.name}`, 'update');
    other.approve(repo, 'b'.repeat(64));
    await ask(`shared-${running.name}`, 'update');
    other.approve(repo, /sha256=([0-9a-f]{64})/.exec(JSON.stringify(unapproved))?.[1]);
    await ask(`shared-${running.name}`, 'update');
    check(`${running.name} to ${other.name}: its commit arrived`, git(join(other.folder, `Shared-${running.name}`), 'rev-parse', 'main'), git(join(running.folder, `Shared-${running.name}`), 'rev-parse', 'main'));
    const gift = `LUDIARS/Gift-${running.name}`;
    const bundle = join(running.folder, 'gift.bundle');
    git(join(running.folder, `Gift-${running.name}`), 'bundle', 'create', bundle, 'refs/heads/main');
    other.approve(gift, createHash('sha256').update(readFileSync(bundle)).digest('hex'));
    await ask(`gift-${running.name}`, 'bootstrap', { bootstrap: { repository: gift } });
    check(`${running.name} to ${other.name}: a new checkout`, git(join(other.folder, `Gift-${running.name}`), 'remote', 'get-url', 'origin'), `https://github.com/${gift}.git`);
    const slow = await send('slow', 'reflect');
    await ask('late', 'restart');
    story.push(await tell(slow));
    await ask('nope', 'restart');
    await ask('slow', 'stash');
  }
  const plain = (name) => stories[name].map((item) => JSON.stringify(item).replaceAll(name, '<me>').replaceAll(name === 'exe' ? 'node' : 'exe', '<other>')
    .replace(/"id":"[^"]+"/g, '"id":0').replace(/"(created_at|started_at|finished_at)":\d+/g, '"$1":0').replace(/[0-9a-f]{40,64}|[0-9a-f]{7}\.\.[0-9a-f]{7}/g, '<hash>'));
  const [byExe, byNode] = [plain('exe'), plain('node')];
  byNode.forEach((wanted, i) => {
    check(`the same story ${i}`, byExe[i], wanted);
    if (values.keep) console.log(`      ${wanted}`);
  });
  check('the one that waited was asked for again', byExe.filter((item) => item.includes('"late"')).map((item) => /reauthoriz/.test(item)), [false]);

  const refused = await call(exe.port, '/api/v1/federation/operations', { method: 'POST', body: {}, headers: { 'x-excubitor-native-token': 'x', 'x-excubitor-native-caller': 'e30' } });
  check('a caller named from outside is nobody', [refused.status, refused.data.error], [401, 'signature_required']);

  await stop(node);
  check('exe: the last values while the source is away', (await exe.resolved()).data.secrets, { MESH_VALUE: '値 of node' });
  const gone = await call(exe.port, '/api/v1/peers/node/test', { method: 'POST', body: {} });
  check('exe: the source is down', [gone.data.ok, gone.data.link], [false, 'down']);
  console.log(failed === 0 ? 'mesh parity: all as expected' : `mesh parity: ${failed} differ`);
} catch (error) {
  failed += 1;
  console.error(String(error?.stack ?? error));
  for (const running of sites) console.error(`--- ${running.name}\n${running.output.split('\n').slice(-15).join('\n')}`);
} finally {
  await Promise.all(sites.map(stop));
  cernere?.close();
  if (values.keep) {
    for (const running of sites) writeFileSync(join(base, `${running.name}.log`), running.output);
    console.log(`kept: ${base}`);
  } else rmSync(base, { recursive: true, force: true });
}
process.exit(failed === 0 ? 0 : 1);
