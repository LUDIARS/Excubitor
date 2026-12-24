#!/usr/bin/env node
// Stage-6c (and 6d, see below) parity: Claude Code on an error task and the crashes handed to Concordia, by excubitor-backend and by the
// Node backend (spec/plan/native-migration.md). POSIX only: the CLIs are small scripts.
//
//   npm run build && node native/tests/parity/auto-fix-parity.mjs [--native <excubitor-backend>] [--keep] [--only <text>]
//
// Two made-up sites in the temp directory, each with its own repositories, database, supervisor that only answers,
// Concordia that writes down what it is asked, and a made-up `claude` and `gh`. Every case runs on both. The answer, the
// run, the error task, what reached the origin and what the programs were given must be the same but for times, ids and
// the site's own folder. No real Claude Code, GitHub, Concordia or Excubitor is touched.
import Database from 'better-sqlite3';
import { execFileSync, spawn } from 'node:child_process';
import { chmodSync, existsSync, mkdirSync, mkdtempSync, readFileSync, rmSync, symlinkSync, writeFileSync } from 'node:fs';
import { createServer as createHttpServer, request as httpRequest } from 'node:http';
import { createServer as createTcpServer } from 'node:net';
import { tmpdir } from 'node:os';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';
import { parseArgs } from 'node:util';

const repo = resolve(dirname(fileURLToPath(import.meta.url)), '..', '..', '..');
const { values } = parseArgs({ options: { native: { type: 'string', default: join(repo, 'build-native', 'excubitor-backend') }, keep: { type: 'boolean', default: false }, only: { type: 'string', default: '' } } });
if (process.platform === 'win32') {
  console.log('auto-fix parity: POSIX only');
  process.exit(0);
}
const base = mkdtempSync(join(tmpdir(), 'ex-auto-fix-parity-'));
const git = (cwd, ...args) => execFileSync('git', ['-c', 'commit.gpgsign=false', ...args], { cwd, encoding: 'utf8', stdio: ['ignore', 'pipe', 'pipe'], env: { ...process.env, ...identity } }).trim();
const identity = {
  GIT_AUTHOR_NAME: 'parity', GIT_AUTHOR_EMAIL: 'parity@example.invalid', GIT_COMMITTER_NAME: 'parity', GIT_COMMITTER_EMAIL: 'parity@example.invalid',
  GIT_AUTHOR_DATE: '2026-01-02T03:04:05Z', GIT_COMMITTER_DATE: '2026-01-02T03:04:05Z',
};
const pause = (ms) => new Promise((done) => setTimeout(done, ms));
const freePort = () => new Promise((done, fail) => {
  const server = createTcpServer();
  server.once('error', fail);
  server.listen(0, '127.0.0.1', () => { const { port } = server.address(); server.close(() => done(port)); });
});

function call(port, method, path, headers = {}, body = '') {
  return new Promise((done, fail) => {
    const req = httpRequest({ host: '127.0.0.1', port, method, path, headers }, (res) => {
      let out = '';
      res.setEncoding('utf8');
      res.on('data', (chunk) => { out += chunk; });
      res.on('end', () => done({ status: res.statusCode, data: /^[[{]/.test(out) ? JSON.parse(out) : out }));
    });
    req.setTimeout(40_000, () => req.destroy(new Error(`timeout ${path}`)));
    req.on('error', fail);
    req.end(body);
  });
}

const program = (path, text) => { writeFileSync(path, `#!${process.execPath}\n${text}`); chmodSync(path, 0o755); };
/** The first line "do: ..." of the error says what this Claude does. */
const claude = `
const { appendFileSync, mkdirSync, readFileSync, writeFileSync } = require('node:fs');
const { execFileSync } = require('node:child_process');
const prompt = readFileSync(0, 'utf8');
const does = /do: ([a-z ]+)/.exec(prompt)?.[1] ?? 'nothing';
const secrets = Object.keys(process.env).filter((name) => /^(ANTHROPIC_|CLAUDECODE$|LICTOR_)/.test(name));
appendFileSync(process.env.PARITY_LOG, JSON.stringify({ claude: process.argv.slice(2), cwd: process.cwd(), prompt, secrets, bash: process.env.CLAUDE_CODE_GIT_BASH_PATH }) + '\\n');
if (does === 'edit') writeFileSync('fixed.txt', 'fixed');
if (does === 'commit') { writeFileSync('own.txt', 'own'); execFileSync('git', ['add', '-A']); execFileSync('git', ['commit', '-q', '-m', 'mine']); }
if (does === 'leave secrets') { writeFileSync('.env', 'A=b'); writeFileSync('a.bak', 'x'); writeFileSync('fine.txt', 'x'); }
if (does === 'fail') { console.log('part'); console.error('REQUIRES_HUMAN: no'); process.exit(3); }
if (does === 'talk') { console.log('あ'.repeat(5000) + 'x'.repeat(4000)); console.error('e'.repeat(5000)); }
console.log('done: ' + does);
`;
const gh = `
const { appendFileSync } = require('node:fs');
appendFileSync(process.env.PARITY_LOG, JSON.stringify({ gh: process.argv.slice(2), cwd: process.cwd() }) + '\\n');
if (process.argv.includes('auto-fix(gamma): do: edit no pull request')) process.exit(1);
console.log('Creating pull request\\nhttps://github.com/LUDIARS/x/pull/7\\n');
`;

function repository(ars, name, files) {
  const dir = join(ars, name);
  mkdirSync(dir, { recursive: true });
  git(dir, 'init', '-q', '-b', 'main');
  for (const [file, text] of Object.entries(files)) writeFileSync(join(dir, file), text);
  git(dir, 'add', '-A');
  git(dir, 'commit', '-q', '-m', 'first');
  const origin = join(ars, '.origins', `${name}.git`);
  git(ars, 'init', '-q', '--bare', '-b', 'main', origin);
  // Only a repository from GitHub's LUDIARS may bring its services; its address leads to the folder beside it.
  git(dir, 'remote', 'add', 'origin', `https://github.com/LUDIARS/${name}.git`);
  git(dir, 'config', `url.${origin}.insteadOf`, `https://github.com/LUDIARS/${name}.git`);
  git(dir, 'push', '-q', '-u', 'origin', 'main');
}

async function site(name, healthPort) {
  const [port, webPort] = [await freePort(), await freePort()];
  const ars = join(base, name);
  const root = join(ars, 'Excubitor');
  const home = join(ars, 'home');
  const bin = join(ars, 'bin');
  for (const dir of [root, home, bin, join(ars, '.origins')]) mkdirSync(dir, { recursive: true });
  for (const part of ['dist', 'node_modules', 'package.json']) symlinkSync(join(repo, part), join(root, part));
  writeFileSync(join(root, 'excubitor.config.yaml'), 'project_versions:\n  excubitor:\n    major: 1\n    minor: 4\n');
  const service = (code, dir, fix, more = '') => `  - code: ${code}\n    name: ${code} service\n    runtime: node\n    cwd: \${ARS_ROOT}/${dir}\n    start_command: node server.js\n${more}${fix ? `    auto_fix: ${fix}\n` : ''}`;
  const health = `    health: { type: http, url: "http://127.0.0.1:${healthPort}/ok" }\n`;
  repository(ars, 'Alpha', { 'a.txt': 'a', 'excubitor.catalog.yaml': `services:\n${service('alpha', 'Alpha', '{ enabled: true, prompt_extra: "mind the gap" }', health)}` });
  repository(ars, 'Beta', { 'a.txt': 'a', 'excubitor.catalog.yaml': `services:\n${service('beta', 'Beta', '{ enabled: true, create_pr: false }', health)}` });
  repository(ars, 'Gamma', { 'a.txt': 'a', 'excubitor.catalog.yaml': `services:\n${service('gamma', 'Gamma', '{ enabled: true, pr_draft: false, branch_prefix: "fix/" }')}` });
  mkdirSync(join(ars, 'Plain'));
  repository(ars, 'Off', { 'a.txt': 'a', 'excubitor.catalog.yaml': `services:\n${service('off', 'Off', '')}${service('plain', 'Off', '{ enabled: true, working_dir: "${ARS_ROOT}/Plain" }')}` });
  repository(ars, 'Anatomia', { 'a.txt': 'a', 'excubitor.catalog.yaml': `services:\n${service('anatomia', 'Anatomia', '')}` });
  program(join(bin, 'claude-of-the-test'), claude);
  program(join(bin, 'gh'), gh);

  const made = { name, ars, root, port, output: '', log: join(ars, 'programs.log'), concordia: [], restarts: [] };
  writeFileSync(made.log, '');
  // Concordia: the task named "known" is there already, "refused" is answered with 500.
  made.web = createHttpServer((req, res) => {
    let text = '';
    req.on('data', (chunk) => { text += chunk; });
    req.on('end', () => {
      made.concordia.push({ method: req.method, url: req.url, type: req.headers['content-type'] ?? null, token: req.headers['x-excubitor-token'] ?? null, body: text });
      res.setHeader('content-type', 'application/json');
      if (req.method === 'GET') return res.end(JSON.stringify({ runs: [{ id: 'run-old', triggered_by: 'excubitor:error-task:known' }, { id: 1 }] }));
      if (text.includes('task refused')) { res.statusCode = 500; return res.end(`{"error":"${'n'.repeat(1200)}"}`); }
      if (text.includes('task nameless')) return res.end('not json');
      return res.end('{"run":{"id":"run-1"}}');
    });
  });
  await new Promise((done) => made.web.listen(webPort, '127.0.0.1', done));
  const endpoint = join(ars, 'control.sock');
  made.supervisor = createTcpServer((socket) => {
    let line = '';
    socket.setEncoding('utf8');
    socket.on('error', () => {});
    socket.on('data', (chunk) => {
      line += chunk;
      if (!line.includes('\n')) return;
      const { operation_id, target, action, actor } = JSON.parse(line);
      const answer = { protocol_version: 1, operation_id };
      if (action === 'restart') {
        made.restarts.push(`${target.code} ${action} ${actor}`);
        const ok = target.code !== 'beta';
        const value = { ok, stdout: '', stderr: ok ? '' : 'does not start', exit_code: ok ? 0 : 7, command: 'restart' };
        Object.assign(answer, ok ? { ok: true, state: 'completed' } : { ok: false, state: 'failed', error: { code: 'control-failed', message: 'does not start' } }, { payload: { kind: 'control-result', value } });
      } else Object.assign(answer, { ok: false, state: 'failed', error: { code: 'refused', message: 'not in this test' } });
      socket.end(`${JSON.stringify(answer)}\n`);
    });
  });
  await new Promise((done) => made.supervisor.listen(endpoint, done));

  const env = {};
  for (const [variable, value] of Object.entries(process.env)) {
    if (!/^(EXCUBITOR_|EX_|INFISICAL|VAULT|LUDIARS|CLOUDFLARE|DISCORD|AWS_|ARS_|DOMAIN_|CLAUDE|ANTHROPIC|LICTOR|CONCORDIA)/.test(variable)) env[variable] = value;
  }
  Object.assign(env, identity, {
    HOME: home, XDG_CONFIG_HOME: join(home, '.config'), XDG_STATE_HOME: join(home, 'state'), PATH: `${bin}:${process.env.PATH}`, PARITY_LOG: made.log,
    CLAUDE_CLI_PATH: join(bin, 'claude-of-the-test'), ANTHROPIC_API_KEY: 'never-passed-on', LICTOR_SESSION: 'x', CLAUDECODE: '1',
    EXCUBITOR_PORT: String(port), EXCUBITOR_ARS_ROOT: ars, EXCUBITOR_CONFIG_PATH: join(home, 'config.enc'), EXCUBITOR_STARTUP_NPM_CHECK: '0', EXCUBITOR_INSTANCE_TOKEN: 'parity',
    EXCUBITOR_CONTROL_ENDPOINT: endpoint, EXCUBITOR_CONCORDIA_URL: `http://127.0.0.1:${webPort}`,
  });
  made.start = (command, args) => {
    made.child = spawn(command, args, { cwd: root, env, stdio: ['ignore', 'pipe', 'pipe'] });
    for (const stream of [made.child.stdout, made.child.stderr]) stream.on('data', (chunk) => { made.output += chunk; });
  };
  return made;
}

const db = (one, work) => {
  const open = new Database(join(one.root, 'data', 'excubitor.sqlite'), { timeout: 5000 });
  try { return work(open); } finally { open.close(); }
};
function addTask(one, { id, code, severity = 'error', summary, excerpt = null, age = 0 }) {
  db(one, (open) => {
    const find = () => open.prepare('SELECT si.id FROM service_instances si JOIN services s ON s.id = si.service_id WHERE s.code = ?').get(code)?.id;
    // The supervisor makes a service's row when it first starts it.
    if (code && !find()) open.prepare("INSERT INTO service_instances (id, service_id) SELECT 'instance-' || code, id FROM services WHERE code = ?").run(code);
    const instance = code ? find() : null;
    if (code && !instance) throw new Error(`${one.name}: no service ${code}`);
    open.prepare('INSERT INTO error_tasks (id, service_instance_id, severity, summary, log_excerpt, first_seen_at, last_seen_at) VALUES (?, ?, ?, ?, ?, ?, ?)')
      .run(id, instance ?? null, severity, summary, excerpt, Date.now() - age, Date.now());
  });
}

/** Without what differs by nature: the folder, the run's id, times and commit names that hold the id. */
function plain(value, one, ids = []) {
  let text = JSON.stringify(value, null, 1).replaceAll(one.ars, '<site>');
  for (const id of ids) text = text.replaceAll(id, '<run>').replaceAll(id.slice(0, 8), '<run8>');
  return text.replace(/"(created_at|started_at|finished_at|updated_at|first_seen_at|last_seen_at|triaged_at|issue_dispatch_next_at)": \d+/g, '"$1": 0')
    .replace(/"commit_hash": "[0-9a-f]{40}"/g, '"commit_hash": "<hash>"')
    .replace(/"et_order": \d+/g, '');
}

const longLog = `${'古いログ '.repeat(4000)}\nthe end`;
/** Meant: the note about a changed worktree stays, how the changed files are listed, two words of the prompt that were broken in the source. */
const meant = (text) => text.replaceAll('git status --porcelain -z --untracked-files=all', 'git status --porcelain').replace(/\\n\\n⚠ read-only contract violated:.*?(?="[,\n])/g, '')
  .replace(/for each[^A-Za-z\\]*(?:E)?use `code`/g, 'for each; use `code`').replace(/medium \/ low[^A-Za-z\\]*(?:E)?and why/g, 'medium / low, and why');

const cases = [
  { name: 'no such task', path: 'none/auto-fix' },
  { name: 'a task without a service', task: { summary: 'x' }, kind: 'auto-fix' },
  { name: 'not switched on', task: { code: 'off', summary: 'x' }, kind: 'auto-fix' },
  { name: 'not switched on (read)', task: { code: 'off', summary: 'x' }, kind: 'investigate' },
  { name: 'repaired', end: 'succeeded ok resolved', task: { code: 'alpha', summary: `do: edit ${'長い'.repeat(60)}`, excerpt: longLog }, kind: 'auto-fix' },
  { name: 'repaired and committed by itself', end: 'succeeded ok resolved', task: { code: 'alpha', summary: 'do: commit' }, kind: 'auto-fix', actor: 'user:1' },
  { name: 'nothing to change', end: 'succeeded ok resolved', task: { code: 'alpha', summary: 'do: nothing', excerpt: 'line' }, kind: 'auto-fix' },
  { name: 'the CLI fails', end: 'failed null open', task: { code: 'alpha', summary: 'do: fail' }, kind: 'auto-fix' },
  { name: 'secrets in the branch', end: 'failed null open', task: { code: 'alpha', summary: 'do: leave secrets' }, kind: 'auto-fix', after: (one) => { git(join(one.ars, 'Alpha'), 'clean', '-fdq'); } },
  { name: 'no restart', end: 'failed still_crashing open', task: { code: 'beta', summary: 'do: edit' }, kind: 'auto-fix' },
  { name: 'no health address, no pull request', end: 'failed not_attempted open', task: { code: 'gamma', summary: 'do: edit no pull request' }, kind: 'auto-fix' },
  { name: 'uncommitted changes in the checkout', task: { code: 'gamma', summary: 'do: edit' }, kind: 'auto-fix', before: (one) => writeFileSync(join(one.ars, 'Gamma', 'mine.txt'), 'mine'), after: (one) => rmSync(join(one.ars, 'Gamma', 'mine.txt'), { force: true }) },
  { name: 'not a repository', end: 'failed null open', task: { code: 'plain', summary: 'do: edit' }, kind: 'auto-fix' },
  { name: 'read', end: 'succeeded null open', task: { code: 'alpha', summary: 'do: talk', excerpt: longLog }, kind: 'investigate' },
  { name: 'read: the CLI fails', end: 'failed null open', task: { code: 'alpha', summary: 'do: fail', excerpt: 'log' }, kind: 'investigate' },
  { name: 'read: it writes', end: 'succeeded null open', task: { code: 'beta', summary: 'do: edit' }, kind: 'investigate', before: (one) => rmSync(join(one.ars, 'Beta', 'fixed.txt'), { force: true }) },
  { name: 'read: not a repository', end: 'succeeded null open', task: { code: 'plain', summary: 'do: nothing' }, kind: 'investigate' },
];

async function perform(one, item, index) {
  item.before?.(one);
  const id = item.path ? item.path.split('/')[0] : `task-${index}`;
  if (item.task) addTask(one, { id, ...item.task });
  const logStart = readFileSync(one.log, 'utf8').length;
  const answer = await call(one.port, 'POST', `/api/v1/error-tasks/${item.path ?? `${id}/${item.kind}`}`, item.actor ? { 'content-type': 'application/json', 'x-excubitor-actor': item.actor } : { 'content-type': 'application/json' });
  const { data } = await call(one.port, 'GET', `/api/v1/auto-fix/runs?error_task_id=${id}`);
  const tasks = db(one, (open) => open.prepare('SELECT * FROM error_tasks WHERE id = ?').all(id)).map((task) => ({ ...task, service_instance_id: null }));
  const programs = readFileSync(one.log, 'utf8').slice(logStart).split('\n').filter(Boolean).map((line) => JSON.parse(line));
  const origins = {};
  const heads = {};
  for (const name of ['Alpha', 'Beta', 'Gamma']) {
    origins[name] = git(join(one.ars, '.origins', `${name}.git`), 'for-each-ref', '--format=%(refname) %(tree) %(contents:subject)');
    heads[name] = git(join(one.ars, name), 'log', '--format=%T %B');
  }
  item.after?.(one);
  const ids = db(one, (open) => open.prepare('SELECT id FROM auto_fix_runs').all()).map((row) => row.id);
  return plain({ answer, runs: data.runs, tasks, programs, origins: Object.fromEntries(Object.entries(origins).map(([k, v]) => [k, v.split('\n').map((l) => ids.reduce((t, i) => t.replaceAll(i.slice(0, 8), '<run8>'), l)).sort()])), heads }, one, ids);
}

const crashes = [
  { id: 'fatal-task', severity: 'fatal', summary: 'restart limit reached (max=3, exit_code=1, signal=none)' },
  { id: 'logged-task', summary: '[Anatomia fatal crash] [anatomia-crash] x', excerpt: `  [anatomia-crash] ${'y'.repeat(5000)}` },
  { id: 'known', severity: 'fatal', summary: 'was asked before' },
  { id: 'refused', severity: 'fatal', summary: 'x' },
  { id: 'nameless', severity: 'fatal', summary: 'x' },
  { id: 'old-task', summary: 'crash long ago', excerpt: 'crash', age: 3_600_000 },
  { id: 'plain-task', summary: 'something else', excerpt: 'harmless' },
];

let failed = 0;
const report = (name, a, b, extra = '') => {
  const [left, right] = [meant(a), meant(b)];
  if (left !== right) failed += 1;
  const lines = (text) => text.split('\n');
  const differ = lines(left).flatMap((line, i) => (line === lines(right)[i] ? [] : [`      C++  ${line.slice(0, 600)}\n      Node ${String(lines(right)[i]).slice(0, 600)}`])).slice(0, 6).join('\n');
  console.log(`${left === right ? 'ok' : 'NG'}  ${name}${extra}${left === right ? '' : `\n${differ}`}`);
};
const sites = [];
const healthy = createHttpServer((req, res) => res.end('ok'));
try {
  await new Promise((done) => healthy.listen(0, '127.0.0.1', done));
  for (const name of ['exe', 'node']) sites.push(await site(name, healthy.address().port));
  const [exe, node] = sites;
  exe.start(resolve(values.native), ['--safe', `--node=${process.execPath}`]);
  node.start(process.execPath, [join(node.root, 'dist', 'server.js'), '--safe']);
  for (const one of sites) {
    for (const deadline = Date.now() + 45_000; ;) {
      if (one.child.exitCode !== null || Date.now() > deadline) throw new Error(`${one.name} did not become ready`);
      if ((await call(one.port, 'GET', '/health').catch(() => null))?.status === 200) break;
      await pause(200);
    }
    if (!values.only) for (const crash of crashes) addTask(one, { code: 'anatomia', ...crash });
  }
  for (const [index, item] of cases.entries()) {
    if (values.only && !item.name.includes(values.only)) continue;
    const [a, b] = await Promise.all(sites.map((one) => perform(one, item, index)));
    const noted = item.name === 'read: it writes' ? a.includes('read-only contract violated') : !a.includes('read-only contract violated');
    if (!noted || /never-passed-on/.test(a)) { failed += 1; console.log(`NG  ${item.name}: ${noted ? 'a secret was passed on' : 'the note about the worktree'}`); }
    const seen = JSON.parse(a);
    const end = seen.runs.map((run) => `${run.state} ${run.verify_result} ${seen.tasks[0].state}`).join();
    if (end !== (item.end ?? '')) { failed += 1; console.log(`NG  ${item.name}: ended as "${end}"`); }
    report(item.name, a, b, `  [${seen.answer.status}]${values.keep ? `\n${a}` : ''}`);
  }
  // Stage 6d: what the jobs on AWS answer without any key; the whole life of a job is in aws_compute_test.
  const target = { id: 'linux', name: ' L ', kind: 'ec2', region: 'us-east-1', maxRuntimeSeconds: 300, image: { kind: 'ami', id: 'ami-01234567' }, instanceType: 't3.micro', subnet: 'subnet-01234567', securityGroup: 'sg-01234567', runners: [{ id: 'r', executable: '/x', inputKeys: [] }] };
  for (const [method, path, body, headers] of [['GET', 'targets'], ['PUT', 'targets/linux', target], ['PUT', 'targets/linux', { ...target, region: 'x' }], ['PUT', 'targets/other', target], ['GET', 'targets'], ['GET', 'orphans'], ['GET', 'jobs?limit=2'], ['GET', 'jobs?limit=0'], ['GET', 'jobs/x'],
    ['POST', 'jobs', {}], ['POST', 'jobs/x/cancel', {}], ['GET', 'targets', undefined, { 'x-forwarded-for': '192.0.2.1' }], ['DELETE', 'targets/linux'], ['DELETE', 'targets/linux'], ['GET', 'nothing']]) {
    if (values.only) break;
    const [a, b] = await Promise.all(sites.map(async (one) => JSON.stringify(await call(one.port, method, `/api/v1/aws-compute/${path}`, { 'content-type': 'application/json', ...headers }, body === undefined ? '' : JSON.stringify(body))).replace(/excubitor-[0-9a-f-]{36}/, '<owner>')));
    report(`aws: ${method} ${path}`, a, b, `  [${JSON.parse(a).status}]`);
  }
  report('restarts', exe.restarts.join('\n'), node.restarts.join('\n'), `  [${exe.restarts.length}]`);
  if (!values.only) {
    for (const deadline = Date.now() + 40_000; Date.now() < deadline && sites.some((one) => one.concordia.filter((asked) => asked.method === 'POST').length < 4);) await pause(500);
    await pause(500);
    const [a, b] = sites.map((one) => plain({
      tasks: db(one, (open) => open.prepare("SELECT * FROM error_tasks WHERE id NOT LIKE 'task-%' ORDER BY id").all()).map((task) => ({ ...task, service_instance_id: null })),
      asked: one.concordia.map((asked) => JSON.stringify(asked).replaceAll(one.ars, '<site>')).sort(),
    }, one));
    report('crashes given to Concordia', a, b, `  [${exe.concordia.length} requests]${values.keep ? `\n${a}` : ''}`);
  }
  console.log(failed === 0 ? 'auto-fix parity: all equal' : `auto-fix parity: ${failed} differ`);
} catch (error) {
  failed += 1;
  console.error(String(error?.stack ?? error));
  for (const one of sites) console.error(`--- ${one.name}\n${one.output.split('\n').slice(-15).join('\n')}`);
} finally {
  healthy.close();
  await Promise.all(sites.map(async (one) => {
    one.supervisor?.close();
    one.web?.close();
    if (!one.child || one.child.exitCode !== null) return;
    one.child.kill('SIGTERM');
    await new Promise((done) => { one.child.once('exit', done); setTimeout(done, 15_000).unref(); });
  }));
  if (values.keep) {
    for (const one of sites) writeFileSync(join(base, `${one.name}.log`), one.output);
    console.log(`kept: ${base}`);
  } else if (existsSync(base)) rmSync(base, { recursive: true, force: true });
}
process.exit(failed === 0 ? 0 : 1);
