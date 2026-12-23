#!/usr/bin/env node
// Stage-5g-2 parity: the same requests done by excubitor-backend and by the Node backend (spec/plan/native-migration.md).
//
//   npm run build && node native/tests/parity/operations-parity.mjs [--native <excubitor-backend>] [--keep] [--only <text>]
//
// Two made-up sites in the temp directory with the same repositories, "exe" and "node", each with its own database and
// at first no supervisor, later one that only answers. Every request goes to both; the record each keeps (status, error, every step and its text) must be
// the same but for times, ids and the site's own folder. Nothing of this machine's Excubitor is read or written.
import { execFileSync, spawn } from 'node:child_process';
import { createHash } from 'node:crypto';
import { existsSync, mkdirSync, mkdtempSync, readFileSync, rmSync, symlinkSync, writeFileSync } from 'node:fs';
import { request as httpRequest } from 'node:http';
import { createServer as createTcpServer } from 'node:net';
import { tmpdir } from 'node:os';
import { dirname, join, parse, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';
import { parseArgs } from 'node:util';

const repo = resolve(dirname(fileURLToPath(import.meta.url)), '..', '..', '..');
const built = join(repo, 'build-native', process.platform === 'win32' ? 'Release/excubitor-backend.exe' : 'excubitor-backend');
const { values } = parseArgs({ options: { native: { type: 'string', default: built }, keep: { type: 'boolean', default: false }, only: { type: 'string', default: '' } } });
const base = mkdtempSync(join(tmpdir(), 'ex-operations-parity-'));
const git = (cwd, ...args) => execFileSync('git', ['-c', 'user.name=parity', '-c', 'user.email=parity@example.invalid', '-c', 'commit.gpgsign=false', ...args], {
  cwd, encoding: 'utf8', stdio: ['ignore', 'pipe', 'pipe'],
  env: { ...process.env, GIT_AUTHOR_DATE: '2026-01-02T03:04:05Z', GIT_COMMITTER_DATE: '2026-01-02T03:04:05Z' },
}).trim();
const freePort = () => new Promise((done, fail) => {
  const server = createTcpServer();
  server.once('error', fail);
  server.listen(0, '127.0.0.1', () => { const { port } = server.address(); server.close(() => done(port)); });
});

function call(port, path, body) {
  return new Promise((done, fail) => {
    const text = body === undefined ? undefined : JSON.stringify(body);
    const req = httpRequest({ host: '127.0.0.1', port, method: text === undefined ? 'GET' : 'POST', path, headers: text === undefined ? {} : { 'content-type': 'application/json' } }, (res) => {
      let out = '';
      res.setEncoding('utf8');
      res.on('data', (chunk) => { out += chunk; });
      res.on('end', () => done({ status: res.statusCode, data: JSON.parse(out) }));
    });
    req.setTimeout(20_000, () => req.destroy(new Error(`timeout ${path}`)));
    req.on('error', fail);
    req.end(text);
  });
}

function commit(dir, files, message) {
  for (const [name, text] of Object.entries(files)) {
    mkdirSync(dirname(join(dir, name)), { recursive: true });
    writeFileSync(join(dir, name), text);
  }
  git(dir, 'add', '-A');
  git(dir, 'commit', '-q', '-m', message);
}

/** A repository with its origin beside it; GitHub's address leads there. */
function repository(ars, name, files) {
  const dir = join(ars, name);
  mkdirSync(dir, { recursive: true });
  git(dir, 'init', '-q', '-b', 'main');
  commit(dir, files, 'first');
  const origin = join(ars, '.origins', `${name}.git`);
  git(ars, 'clone', '-q', '--bare', dir, origin);
  git(dir, 'remote', 'add', 'origin', `https://github.com/LUDIARS/${name}.git`);
  git(dir, 'config', `url.${origin}.insteadOf`, `https://github.com/LUDIARS/${name}.git`);
  git(dir, 'fetch', '-q', 'origin');
  return dir;
}

/** A commit someone else pushed. */
function push(site, name, files) {
  const work = join(site.ars, '.work', `${name}-${site.pushes += 1}`);
  git(site.ars, 'clone', '-q', join(site.ars, '.origins', `${name}.git`), work);
  commit(work, files, `change ${site.pushes}`);
  git(work, 'push', '-q', 'origin', 'main');
}

const service = (code, more) => `  - code: ${code}\n    name: ${code}\n    runtime: node\n    command: node server.js\n    autostart: false\n${Object.entries(more).map(([key, value]) => `    ${key}: ${value}\n`).join('')}`;
const buildScript = (text) => JSON.stringify({ name: 'parity', version: '1.0.0', private: true, scripts: { build: `node -e "console.log('${text}')"` } });
const manifest = (code) => JSON.stringify({ version: 1, service: code, setup: 'scripts/setup.mjs', data: { export: 'scripts/export.mjs', import: 'scripts/import.mjs' } });

function site(name, port) {
  const ars = join(base, name);
  const root = join(ars, 'Excubitor');
  const home = join(ars, 'home');
  for (const dir of [root, home, join(ars, '.origins'), join(ars, '.work'), join(home, 'taildrop')]) mkdirSync(dir, { recursive: true });
  for (const part of ['dist', 'node_modules']) symlinkSync(join(repo, part), join(root, part), 'junction');
  const own = JSON.parse(readFileSync(join(repo, 'package.json'), 'utf8'));
  writeFileSync(join(root, 'package.json'), JSON.stringify({ ...own, scripts: { build: `node -e "console.log('itself')"` } }));
  writeFileSync(join(root, 'excubitor.config.yaml'), 'project_versions:\n  excubitor:\n    major: 1\n    minor: 4\n');
  writeFileSync(join(root, '.gitignore'), 'dist\nnode_modules\ndata\nlogs\n');
  git(root, 'init', '-q', '-b', 'main');
  git(root, 'remote', 'add', 'origin', 'https://github.com/LUDIARS/Excubitor.git');
  git(root, 'config', `url.${join(ars, '.origins', 'gone.git')}.insteadOf`, 'https://github.com/LUDIARS/Excubitor.git');
  git(root, 'add', '-A');
  git(root, 'commit', '-q', '-m', 'first');

  repository(ars, 'Alpha', {
    'package.json': buildScript('built one'), '.gitignore': 'node_modules\n',
    'excubitor.catalog.yaml': `services:\n${service('alpha', { cwd: '${ARS_ROOT}/Alpha', repo: 'LUDIARS/Alpha' })}${service('alpha-made', { cwd: '${ARS_ROOT}/Alpha', build_command: 'echo made && exit 3' })}`,
  });
  repository(ars, 'Beta', { 'excubitor.catalog.yaml': `services:\n${service('beta', { cwd: '${ARS_ROOT}/Beta', repo: 'LUDIARS/Beta' })}` });
  const setup = 'import { writeFileSync } from "node:fs"; writeFileSync("node_modules_setup", process.env.EXCUBITOR_URL ? "ready" : "no"); console.log("SECRET");\n';
  repository(ars, 'Boot', {
    'excubitor.catalog.yaml': `services:\n${service('boot', { cwd: '${ARS_ROOT}/Boot', repo: 'LUDIARS/Boot' })}${service('boot-broken', { cwd: '${ARS_ROOT}/Boot', repo: 'LUDIARS/Boot' })}`,
    'excubitor.bootstrap.json': manifest('boot'), 'excubitor.bootstrap.boot-broken.json': manifest('boot-broken').replace('scripts/import.mjs', 'scripts/none.mjs'),
    'scripts/setup.mjs': setup, '.gitignore': 'node_modules_setup\n',
    'scripts/export.mjs': 'import { writeFileSync } from "node:fs"; writeFileSync(process.argv[process.argv.indexOf("--output") + 1], "the data");\n',
    'scripts/import.mjs': 'process.exit(4);\n',
  });
  // The scripts are checked against GitHub's address as git tells it: without the detour.
  git(join(ars, 'Boot'), 'config', '--unset', `url.${join(ars, '.origins', 'Boot.git')}.insteadOf`);
  writeFileSync(join(home, 'taildrop', 'moved.bundle'), 'the data');
  git(join(ars, 'Beta'), 'checkout', '-q', '-b', 'topic');
  const env = {};
  for (const [variable, value] of Object.entries(process.env)) {
    if (!/^(EXCUBITOR_|EX_|INFISICAL|VAULT|LUDIARS|CLOUDFLARE|DISCORD|AWS_|ARS_|DOMAIN_)/.test(variable)) env[variable] = value;
  }
  Object.assign(env, {
    HOME: home, USERPROFILE: home, XDG_CONFIG_HOME: join(home, '.config'), APPDATA: join(home, 'AppData'), LOCALAPPDATA: join(home, 'LocalAppData'),
    EXCUBITOR_PORT: String(port), EXCUBITOR_ARS_ROOT: ars, EXCUBITOR_CONFIG_PATH: join(home, 'config.enc'), EXCUBITOR_STARTUP_NPM_CHECK: '0', EXCUBITOR_INSTANCE_TOKEN: 'parity',
    EXCUBITOR_CONTROL_ENDPOINT: process.platform === 'win32' ? `\\\\.\\pipe\\${parse(base).name}-${name}` : join(base, `${name}.sock`),
    GIT_AUTHOR_NAME: 'parity', GIT_AUTHOR_EMAIL: 'parity@example.invalid', GIT_COMMITTER_NAME: 'parity', GIT_COMMITTER_EMAIL: 'parity@example.invalid',
  });
  const made = { name, ars, root, port, output: '', pushes: 0, child: null };
  made.endpoint = env.EXCUBITOR_CONTROL_ENDPOINT;
  made.start = (command, args) => {
    made.child = spawn(command, args, { cwd: root, env, stdio: ['ignore', 'pipe', 'pipe'] });
    for (const stream of [made.child.stdout, made.child.stderr]) stream.on('data', (chunk) => { made.output += chunk; });
  };
  return made;
}

/** A supervisor that starts nothing: it says what it was asked. "boot" runs from the moment it is started. */
function supervise(one) {
  one.asked = [];
  let bootRuns = false;
  one.supervisor = createTcpServer((socket) => {
    let line = '';
    socket.setEncoding('utf8');
    socket.on('error', () => {});
    socket.on('data', (chunk) => {
      line += chunk;
      if (!line.includes('\n')) return;
      const { operation_id, target, action, actor, dispatch } = JSON.parse(line);
      one.asked.push(`${target.code ?? target.kind} ${action} ${dispatch ?? ''} ${actor}`);
      const answer = { protocol_version: 1, operation_id };
      if (target.kind === 'excubitor') Object.assign(answer, { ok: false, state: 'failed', error: { code: 'refused', message: 'not in this test' } });
      else if (action === 'status') {
        const running = target.code === 'boot' && bootRuns;
        Object.assign(answer, { ok: true, state: 'completed', payload: { kind: 'service-status', code: target.code, runtime: 'node', state: running ? 'running' : 'stopped', running, pid: null } });
      } else {
        const ok = target.code !== 'beta';
        bootRuns ||= target.code === 'boot';
        const value = { ok, stdout: 'out', stderr: ok ? '' : 'beta does not start', exit_code: ok ? 0 : 7, command: `${action} ${target.code}` };
        Object.assign(answer, ok ? { ok: true, state: 'completed' } : { ok: false, state: 'failed', error: { code: 'control-failed', message: 'beta does not start' } }, { payload: { kind: 'control-result', value } });
      }
      socket.end(`${JSON.stringify(answer)}\n`);
    });
  });
  return new Promise((done) => one.supervisor.listen(one.endpoint, done));
}

/** The record without what differs by nature. */
function plain(record, one) {
  const text = JSON.stringify(record).replaceAll(one.ars, '<site>').replaceAll(record.id, '<id>')
    .replace(/stash commit [0-9a-f]{40}/g, 'stash commit <hash>').replace(/"(created_at|started_at|finished_at)":\d+/g, '"$1":0')
    .replace(/in \d+m?s/g, 'in <time>').replaceAll(one.endpoint, '<endpoint>');
  return text;
}

const of = (code, action, more = {}) => ({ target: code === null ? { kind: 'excubitor' } : { kind: 'service', code }, action, ...more });
const artifact = (name, more = {}) => ({ data: { artifact: name, ...more } });
const boot = { bootstrap: { repository: 'LUDIARS/Boot' } };
/** name, request, what happens to each site before it, and what must be true after. */
const cases = [
  { name: 'restart without a supervisor', body: of('alpha', 'restart') },
  { name: 'update: nothing new', body: of('alpha', 'update') },
  { name: 'update: a new commit', body: of('alpha', 'update'), before: (one) => push(one, 'Alpha', { 'new.txt': 'x' }), after: (one) => existsSync(join(one.ars, 'Alpha', 'new.txt')) },
  { name: 'deploy', body: of('alpha', 'deploy'), before: (one) => push(one, 'Alpha', { 'package.json': buildScript('built two') }) },
  { name: 'reflect', body: of('alpha', 'reflect') },
  { name: 'reflect: the build fails', body: of('alpha-made', 'reflect') },
  { name: 'reflect: nothing to build', body: of('beta', 'reflect') },
  { name: 'update: another branch', body: of('beta', 'update') },
  { name: 'update: refused while dirty', body: of('alpha', 'update'), before: (one) => writeFileSync(join(one.ars, 'Alpha', 'left.txt'), 'left') },
  { name: 'stash', body: of('alpha', 'stash'), after: (one) => !existsSync(join(one.ars, 'Alpha', 'left.txt')) && git(join(one.ars, 'Alpha'), 'stash', 'list').includes('Excubitor operation') },
  { name: 'stash: nothing there', body: of('alpha', 'stash') },
  { name: 'update: refused when ahead', body: of('alpha', 'update'), before: (one) => commit(join(one.ars, 'Alpha'), { 'own.txt': 'own' }, 'own') },
  { name: 'restart', body: of('alpha', 'restart'), before: supervise },
  { name: 'restart fails', body: of('beta', 'restart') },
  { name: 'reflect and restart', body: of('beta', 'reflect') },
  { name: 'data export', body: of('boot', 'data-export', artifact('first')) },
  { name: 'bootstrap', body: of('boot', 'bootstrap', { bootstrap: { ...boot.bootstrap, start: false } }), after: (one) => readFileSync(join(one.ars, 'Boot', 'node_modules_setup'), 'utf8') === 'ready' },
  { name: 'bootstrap: a broken contract', body: of('boot-broken', 'bootstrap', boot) },
  { name: 'bootstrap: not in the catalog', body: of('unknown', 'deploy', boot) },
  { name: 'data import', body: of('boot', 'data-import', artifact('moved', { sha256: createHash('sha256').update('the data').digest('hex') })) },
  { name: 'data import: another file', body: of('boot', 'data-import', artifact('moved', { sha256: 'a'.repeat(64) })) },
  { name: 'data import: no file', body: of('boot', 'data-import', artifact('none', { sha256: 'a'.repeat(64) })) },
  { name: 'data export: again', body: of('boot', 'data-export', artifact('first')) },
  { name: 'bootstrap and start', body: of('boot', 'bootstrap', boot) },
  { name: 'data export: while it runs', body: of('boot', 'data-export', artifact('second')) },
  { name: 'concordia: not here', body: of('concordia', 'concordia-federation-site', { federation_site: { hq_url: 'wss://hq.test', site_id: 'site-a', token: 'NEVER-SHOWN' } }) },
  { name: 'concordia: in the catalog', body: of('beta', 'concordia-federation-site', { federation_site: { hq_url: 'wss://hq.test', site_id: 'site-a', token: 'NEVER-SHOWN' } }) },
  { name: 'excubitor: restart refused', body: of(null, 'restart') },
  { name: 'excubitor: reflect', body: of(null, 'reflect') },
  { name: 'excubitor: deploy without its origin', body: of(null, 'deploy') },
  { name: 'excubitor: update without its origin', body: of(null, 'update') },
  { name: 'excubitor: stash', body: of(null, 'stash'), before: (one) => writeFileSync(join(one.root, 'left.txt'), 'left') },
];

async function perform(one, item) {
  await item.before?.(one);
  const accepted = await call(one.port, '/api/v1/operations', item.body);
  const id = accepted.data.operation?.id;
  if (!id) return { status: accepted.status, answer: JSON.stringify(accepted.data).replaceAll(one.ars, '<site>') };
  for (const deadline = Date.now() + 60_000; ;) {
    const { operation } = (await call(one.port, `/api/v1/operations/${id}`)).data;
    if (!['queued', 'running', 'restarting'].includes(operation.status)) return { status: accepted.status, answer: plain(operation, one), right: item.after?.(one) ?? true };
    if (Date.now() > deadline) throw new Error(`${item.name}: ${one.name} did not finish`);
    await new Promise((done) => setTimeout(done, 100));
  }
}

let failed = 0;
const sites = [];
try {
  for (const name of ['exe', 'node']) sites.push(site(name, await freePort()));
  const [exe, node] = sites;
  exe.start(resolve(values.native), ['--safe', `--node=${process.execPath}`]);
  node.start(process.execPath, [join(node.root, 'dist', 'server.js'), '--safe']);
  for (const one of sites) {
    for (const deadline = Date.now() + 45_000; ;) {
      if (one.child.exitCode !== null || Date.now() > deadline) throw new Error(`${one.name} did not become ready`);
      if ((await call(one.port, '/health').catch(() => null))?.status === 200) break;
      await new Promise((done) => setTimeout(done, 200));
    }
  }
  for (const item of cases) {
    if (values.only && !item.name.includes(values.only)) continue;
    const [a, b] = await Promise.all(sites.map((one) => perform(one, item)));
    const same = a.status === b.status && a.answer === b.answer && a.right !== false && b.right !== false;
    const leaked = [a, b].some((result) => /NEVER-SHOWN|SECRET/.test(result.answer));
    if (!same || leaked) failed += 1;
    console.log(`${same && !leaked ? 'ok' : 'NG'}  ${item.name}  [${a.status}]${values.keep ? `\n      ${a.answer}` : ''}${same ? '' : `\n      C++  ${a.right} ${a.answer}\n      Node ${b.right} ${b.answer}`}`);
  }
  const [told, toldByNode] = sites.map((one) => (one.asked ?? []).join('\n'));
  if (told !== toldByNode) failed += 1;
  console.log(`${told === toldByNode ? 'ok' : 'NG'}  what the supervisor was asked${told === toldByNode ? '' : `\n--- C++\n${told}\n--- Node\n${toldByNode}`}`);
  console.log(failed === 0 ? 'operations parity: all equal' : `operations parity: ${failed} differ`);
} catch (error) {
  failed += 1;
  console.error(String(error?.stack ?? error));
  for (const one of sites) console.error(`--- ${one.name}\n${one.output.split('\n').slice(-15).join('\n')}`);
} finally {
  await Promise.all(sites.map(async (one) => {
    one.supervisor?.close();
    if (!one.child || one.child.exitCode !== null) return;
    one.child.kill('SIGTERM');
    await new Promise((done) => { one.child.once('exit', done); setTimeout(done, 15_000).unref(); });
  }));
  if (values.keep) {
    for (const one of sites) writeFileSync(join(base, `${one.name}.log`), one.output);
    console.log(`kept: ${base}`);
  } else rmSync(base, { recursive: true, force: true });
}
process.exit(failed === 0 ? 0 : 1);
