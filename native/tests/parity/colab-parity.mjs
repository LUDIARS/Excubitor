#!/usr/bin/env node
// Stage-6e parity: a Colab job asked for by one site of a mesh and run by the other, once with excubitor-backend as the site that
// runs it and once with the Node backend (spec/plan/native-migration.md, spec/feature/colab-site-runner.md).
//
//   npm run build && node native/tests/parity/colab-parity.mjs [--native <excubitor-backend>] [--keep]
//
// The `colab` command is a made-up one, which writes down how it was called; nothing is asked of Google. Both versions refuse to start
// it as root, or while ~/.config/colab-cli/settings.json of the user who runs this does not say "enable_update_check": false, so this
// must be a user of its own who has that file. Linux and macOS only.
import { spawn } from 'node:child_process';
import { createHash } from 'node:crypto';
import { chmodSync, cpSync, mkdirSync, mkdtempSync, readFileSync, realpathSync, rmSync, symlinkSync, writeFileSync } from 'node:fs';
import { homedir, tmpdir, userInfo } from 'node:os';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';
import { parseArgs } from 'node:util';
import { authority, call, certificates, freePort, keyPair, meshPolicy, ownEnvironment, stop } from './support/mesh.mjs';

const settled = () => {
  try { return JSON.parse(readFileSync(join(homedir(), '.config', 'colab-cli', 'settings.json'), 'utf8')).enable_update_check === false; } catch { return false; }
};
if (process.platform === 'win32' || userInfo().uid === 0 || !settled()) {
  console.log('colab parity: not run (it needs a user other than root, on Linux or macOS, whose colab-cli settings turn the update check off)');
  process.exit(0);
}
const repo = resolve(dirname(fileURLToPath(import.meta.url)), '..', '..', '..');
const { values } = parseArgs({
  options: { native: { type: 'string', default: join(repo, 'build-native', 'excubitor-backend') }, keep: { type: 'boolean', default: false } },
});
const base = realpathSync(mkdtempSync(join(tmpdir(), 'ex-colab-parity-')));
const sha256 = (text) => createHash('sha256').update(text).digest('hex');
const pause = (ms) => new Promise((done) => setTimeout(done, ms));
const program = 'print(1)\n';
const revision = '2'.repeat(40);

/** What it does is in the file "mode" beside it; the runtimes at "Google" in the file "runtimes". */
const colab = `#!${process.execPath}
const { appendFileSync, readFileSync, writeFileSync } = require('node:fs');
const { createHash } = require('node:crypto');
const { join } = require('node:path');
const own = (name) => join(__dirname, name);
const read = (name) => { try { return readFileSync(own(name), 'utf8'); } catch { return ''; } };
const mode = read('mode');
const args = process.argv.slice(2);
appendFileSync(own('calls.log'), JSON.stringify({ args, cwd: process.cwd(), env: process.env, tty: Boolean(process.stdin.isTTY) }) + '\\n');
const command = args[2] === '--config' ? args[4] : args[2];
const rest = args.slice(5);
if (mode === 'signed out') { console.error('login needed'); process.exit(1); }
if (command === 'new' && mode === 'no runtime') process.exit(2);
if (command === 'new') writeFileSync(own('runtimes'), rest[1]);
if (command === 'stop') writeFileSync(own('runtimes'), '');
if (command === 'sessions') {
  if (mode === 'talks') console.error('a warning');
  const name = read('runtimes');
  console.log(name ? 'Sessions:\\n[' + name + '] endpoint-7 | Hardware: T4 | Shape: Standard | Variant: GPU' : '[colab] No active sessions found on server.');
}
if (command === 'exec') {
  const input = JSON.parse(rest[5].slice('CC_CLOUD_INPUT='.length));
  writeFileSync(own('input'), JSON.stringify(input));
  if (mode === 'endless') setInterval(() => {}, 1000);
  if (mode === 'breaks') process.exit(1);
}
if (command === 'download') {
  const { attemptId, sourceRevision } = JSON.parse(read('input'));
  const sum = (text) => createHash('sha256').update(text).digest('hex');
  const model = 'モデル';
  const report = { version: 1, attemptId, sourceRevision, exitCode: mode === 'exit 3' ? 3 : 0, metrics: { loss: 0.25 },
    checkpoints: [{ name: 'model.bin', bytes: Buffer.byteLength(model), sha256: sum(model) }], ...(mode === 'says more' ? { extra: 1 } : {}) };
  writeFileSync(rest[3], rest[2] === 'content/cc-result.json' ? JSON.stringify(report) : mode === 'other bytes' ? 'モデレ' : model);
}
`;

function site(name, other, { port, meshPort, authorityPort, key }) {
  const root = join(base, name, 'Excubitor');
  const home = join(base, name, 'home');
  const bin = join(base, name, 'bin');
  const jobs = join(base, name, 'jobs');
  for (const dir of [root, home, bin, jobs]) mkdirSync(dir, { recursive: true });
  chmodSync(jobs, 0o700);
  for (const part of ['dist', 'node_modules']) symlinkSync(join(repo, part), join(root, part));
  cpSync(join(repo, 'package.json'), join(root, 'package.json'));
  writeFileSync(join(root, 'excubitor.config.yaml'), 'project_versions:\n  excubitor:\n    major: 1\n    minor: 4\n');
  writeFileSync(join(bin, 'colab'), colab, { mode: 0o755 });
  writeFileSync(join(bin, 'mode'), '');
  writeFileSync(join(bin, 'calls.log'), '');
  writeFileSync(join(bin, 'train.py'), program);
  const settings = {
    colab: {
      enabled: true, cliPath: join(bin, 'colab'), jobRoot: jobs, osUser: userInfo().username, ownerId: 'owner', hqPeerId: other, maxRuntimeSeconds: 600,
      programs: { train: { path: join(bin, 'train.py'), sourceRevision: revision, sha256: sha256(program), gpu: 'T4', outputs: ['model.bin'] } },
    },
    hq: { sitePeerId: other },
  };
  writeFileSync(join(home, 'colab.json'), JSON.stringify(settings));
  writeFileSync(join(home, 'mesh.json'), JSON.stringify(meshPolicy(name, other, authorityPort)));
  const env = {
    ...ownEnvironment(), HOME: home, XDG_CONFIG_HOME: join(home, '.config'), APPDATA: join(home, 'AppData'),
    EXCUBITOR_PORT: String(port), EXCUBITOR_ARS_ROOT: join(base, name), EXCUBITOR_CONFIG_PATH: join(home, 'config.enc'), EXCUBITOR_NODE_NAME: `site ${name}`,
    EXCUBITOR_STARTUP_NPM_CHECK: '0', EXCUBITOR_INSTANCE_TOKEN: 'parity', EXCUBITOR_CONTROL_ENDPOINT: join(base, name, 'control.sock'),
    EXCUBITOR_MESH_SECURITY_FILE: join(home, 'mesh.json'), EXCUBITOR_FEDERATION_LISTEN: `127.0.0.1:${meshPort}`,
    EXCUBITOR_FEDERATION_TLS_CERT_FILE: join(base, 'site.pem'), EXCUBITOR_FEDERATION_TLS_KEY_FILE: join(base, 'site.key'),
    EXCUBITOR_COLAB_CONFIG_FILE: join(home, 'colab.json'),
    PARITY_CLIENT: name, PARITY_SECRET: `secret-${name}`, PARITY_KEY: key.privateKey,
    NODE_EXTRA_CA_CERTS: join(base, 'ca.pem'), SSL_CERT_FILE: join(base, 'ca.pem'),
  };
  const made = { name, port, meshPort, output: '', child: null };
  made.mode = (mode) => writeFileSync(join(bin, 'mode'), mode);
  made.appears = (id) => writeFileSync(join(bin, 'runtimes'), `ex-${id}`);
  made.calls = () => readFileSync(join(bin, 'calls.log'), 'utf8').trim().split('\n');
  /** The command itself has begun (the phase says so a little earlier). */
  made.executes = async (id) => {
    for (const until = Date.now() + 20_000; !made.calls().some((line) => line.includes(`"exec","-s","ex-${id}"`)); await pause(30)) {
      if (Date.now() > until) throw new Error(`${name}: ${id} was not executed`);
    }
  };
  made.start = async () => {
    const [command, args] = name === 'exe' ? [resolve(values.native), [`--node=${process.execPath}`]] : [process.execPath, [join(root, 'dist', 'server.js')]];
    made.child = spawn(command, args, { cwd: root, env, stdio: ['ignore', 'pipe', 'pipe'] });
    for (const stream of [made.child.stdout, made.child.stderr]) stream.on('data', (chunk) => { made.output += chunk; });
    for (const until = Date.now() + 45_000; ;) {
      if (made.child.exitCode !== null || Date.now() > until) throw new Error(`${name} did not become ready`);
      const [health, self] = await Promise.all(['/health', '/api/v1/federation/self'].map((path) => call(port, path).catch(() => null)));
      if (health?.status === 200 && self?.data?.listener?.listening?.length === 1) return;
      await pause(200);
    }
  };
  return made;
}

/** The whole story of the site `asked`, as `head` (its head office) and its own screen see it. */
async function story(head, asked) {
  const told = [];
  const tell = (what, answer) => {
    const file = answer.headers['x-artifact-sha256'] ? [answer.headers['content-type'], answer.headers['content-length'], answer.headers['content-disposition'], answer.headers['x-artifact-sha256']] : [];
    told.push([what, answer.status, answer.data, ...file]);
    return answer.data;
  };
  const jobs = `/api/v1/colab/peers/${asked.name}/jobs`;
  const ask = (suffix, body, options = {}) => call(head.port, jobs + suffix, { method: body === undefined ? 'GET' : 'POST', body, ...options });
  const own = (path, method = 'GET') => call(asked.port, `/api/v1/colab/site${path}`, { method, ...(method === 'POST' ? { body: {} } : {}) });
  const request = (key, more = {}) => ({
    idempotencyKey: key, ownerId: 'owner', ownerStart: true, programId: 'train', sourceRevision: revision, programSha256: sha256(program), gpu: 'T4',
    deadlineAt: Date.now() + 300_000, code: 'public', data: 'non_confidential', ...more,
  });
  const until = async (id, reached) => {
    for (const end = Date.now() + 40_000; Date.now() < end;) {
      const { data } = await ask(`/${id}`);
      if (reached(data)) return data;
      await pause(50);
    }
    throw new Error(`${asked.name}: the job does not go on: ${JSON.stringify((await ask(`/${id}`)).data)}`);
  };
  const over = (data) => ['released', 'release_unknown'].includes(data.phase);
  const none = '11111111-2222-4333-8444-555555555555';

  tell('the site before', await own(''));
  tell('ready?', await own('/readiness', 'POST'));
  tell('the site after', await own(''));
  tell('through a proxy', await call(head.port, jobs, { method: 'POST', body: request('p'), headers: { 'x-forwarded-for': '203.0.113.9' } }));
  tell('the own screen through a proxy', await call(asked.port, '/api/v1/colab/site', { headers: { 'cf-connecting-ip': '203.0.113.9' } }));
  tell('a site nobody named', await call(head.port, '/api/v1/colab/peers/other/jobs', { method: 'POST', body: request('p') }));
  tell('not a request', await ask('', { ...request('p'), more: 1 }));
  tell('too long', await ask('', { ...request('p'), more: 'x'.repeat(5000) }));
  tell('no such job', await ask(`/${none}`));
  tell('not a job', await ask('/one'));
  tell('no job to cancel', await ask(`/${none}/cancel`, {}));
  tell('no job to cancel here', await own(`/jobs/${none}/cancel`, 'POST'));
  tell('no job to collect from', await ask(`/${none}/collect`, {}));
  tell('without a signature', await call(asked.port, `/api/v1/federation/colab/jobs/${none}`));
  tell('another owner', await ask('', request('p', { ownerId: 'someone' })));
  tell('another program', await ask('', request('p', { programId: 'other' })));
  tell('another digest', await ask('', request('p', { programSha256: '3'.repeat(64) })));
  tell('too late', await ask('', request('p', { deadlineAt: Date.now() - 1000 })));
  asked.mode('signed out');
  tell('signed out', await ask('', request('p')));
  asked.mode('');

  const first = request('attempt-1');
  const { id } = tell('a job', await ask('', first));
  tell('another at the same time', await ask('', request('attempt-0')));
  tell('the same key for something else', await ask('', { ...first, deadlineAt: first.deadlineAt + 1 }));
  await until(id, over);
  tell('it ended', await ask(`/${id}`));
  tell('asked for again', await ask('', first));
  tell('its files', await ask(`/${id}/collect`, {}));
  tell('its report', await ask(`/${id}/collect`, { name: 'cc-result.json' }));
  tell('its model', await ask(`/${id}/collect`, { name: 'model.bin' }));
  tell('no such file', await ask(`/${id}/collect`, { name: 'other.bin' }));
  tell('a path', await ask(`/${id}/collect`, { name: '../model.bin' }));
  tell('cancelled when it is over', await ask(`/${id}/cancel`, {}));

  let count = 1;
  for (const mode of ['exit 3', 'breaks', 'other bytes', 'says more', 'talks']) {
    asked.mode(mode);
    const started = (await ask('', request(`attempt-${++count}`))).data;
    // With a warning beside it the list counts for nothing, so its runtime stays unknown until the next look.
    await until(started.id, over);
    if (mode === 'talks') { asked.mode(''); asked.appears(started.id); await until(started.id, (data) => data.phase === 'released'); }
    tell(mode, await ask(`/${started.id}`));
    tell(`${mode}: files`, await ask(`/${started.id}/collect`, {}));
  }
  asked.mode('endless');
  for (const by of ['the head office', 'the own screen']) {
    const started = (await ask('', request(`attempt-${++count}`))).data;
    await asked.executes(started.id);
    tell(`the site while it runs`, await own(''));
    tell(`cancelled by ${by}`, by === 'the own screen' ? await own(`/jobs/${started.id}/cancel`, 'POST') : await ask(`/${started.id}/cancel`, {}));
    await until(started.id, over);
    tell('after that', await ask(`/${started.id}`));
  }
  const short = (await ask('', request(`attempt-${++count}`, { deadlineAt: Date.now() + 2500 }))).data;
  await until(short.id, over);
  tell('at its deadline', await ask(`/${short.id}`));
  asked.mode('no runtime');
  const lost = (await ask('', request(`attempt-${++count}`))).data;
  await until(lost.id, over);
  tell('no runtime', { ...await ask(`/${lost.id}`) });
  tell('it keeps the place', await ask('', request('attempt-0')));
  return { told, lost };
}

const plain = (text, name) => text.replaceAll(base, '<base>').replaceAll(new RegExp(`\\b${name}\\b`, 'g'), '<me>').replaceAll(new RegExp(`\\b${name === 'exe' ? 'node' : 'exe'}\\b`, 'g'), '<other>')
  .replace(/[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}/g, '<id>').replace(/\b1[0-9]{12}\b/g, '0');
let failed = 0;
function compare(what, is, wanted) {
  for (let i = 0; i < Math.max(is.length, wanted.length); ++i) {
    const same = is[i] === wanted[i];
    if (!same) failed += 1;
    if (!same || values.keep) console.log(`${same ? 'ok' : 'NG'}  ${what} ${i}\n      exe  ${is[i]?.slice(0, 900)}${same ? '' : `\n      node ${wanted[i]?.slice(0, 900)}`}`);
  }
  console.log(`${what}: ${wanted.length} compared`);
}

let sites = [];
let cernere = null;
try {
  certificates(base);
  const keys = { exe: keyPair(), node: keyPair() };
  cernere = authority(base, keys);
  await new Promise((done) => cernere.listen(0, '127.0.0.1', done));
  const ports = { exe: [await freePort(), await freePort()], node: [await freePort(), await freePort()] };
  const make = (name, other) => site(name, other, { port: ports[name][0], meshPort: ports[name][1], authorityPort: cernere.address().port, key: keys[name] });
  const [exe, node] = sites = [make('exe', 'node'), make('node', 'exe')];
  await Promise.all(sites.map((one) => one.start()));
  const { default: Database } = await import(join(repo, 'node_modules', 'better-sqlite3', 'lib', 'index.js'));
  const pairs = [[node, exe], [exe, node]];
  for (const [head, asked] of pairs) {
    const db = new Database(join(base, head.name, 'Excubitor', 'data', 'excubitor.sqlite'));
    db.prepare('INSERT INTO remote_peers (id, name, base_url, token) VALUES (?, ?, ?, ?)').run(asked.name, `peer ${asked.name}`, `https://127.0.0.1:${asked.meshPort}`, 'unused');
    db.close();
    await call(head.port, '/api/v1/peers');  // also refreshes what requests are checked against
  }
  const stories = await Promise.all(pairs.map(([head, asked]) => story(head, asked)));
  // A runtime appears under the lost job's name: found by the next look, stopped and released.
  await Promise.all(pairs.map(async ([head, asked], i) => {
    const { told, lost } = stories[i];
    asked.appears(lost.id);
    asked.mode('endless');
    const path = `/api/v1/colab/peers/${asked.name}/jobs`;
    const state = async (id) => (await call(head.port, `${path}/${id}`)).data;
    for (const end = Date.now() + 40_000; (await state(lost.id)).phase !== 'released' && Date.now() < end;) await pause(200);
    told.push(['found later', await state(lost.id)]);
    const last = (await call(head.port, path, { method: 'POST', body: {
      idempotencyKey: 'last', ownerId: 'owner', ownerStart: true, programId: 'train', sourceRevision: revision, programSha256: sha256(program), gpu: 'T4',
      deadlineAt: Date.now() + 300_000, code: 'public', data: 'non_confidential' } })).data;
    await asked.executes(last.id);
    stories[i].last = last.id;
  }));
  // Both end with a job in progress: it is stopped and given back, by this process or the next one.
  await Promise.all(sites.map(stop));
  await Promise.all(sites.map((one) => one.start()));
  for (const [i, [head, asked]] of pairs.entries()) {
    const path = `/api/v1/colab/peers/${asked.name}/jobs/${stories[i].last}`;
    let state;
    for (const end = Date.now() + 40_000; (state = (await call(head.port, path)).data).phase !== 'released' && Date.now() < end;) await pause(200);
    stories[i].told.push(['after a restart', state]);
  }
  const [byExe, byNode] = stories.map(({ told }, i) => told.map((entry) => plain(JSON.stringify(entry), pairs[i][1].name)));
  compare('what the head office and the screen saw', byExe, byNode);
  const [exeCalls, nodeCalls] = [exe, node].map((one) => one.calls().map((line) => plain(line, one.name)));
  compare('how the command was called', exeCalls, nodeCalls);
  console.log(failed === 0 ? 'colab parity: all equal' : `colab parity: ${failed} differ`);
} catch (error) {
  failed += 1;
  console.error(String(error?.stack ?? error));
  for (const one of sites) console.error(`--- ${one.name}\n${one.output.split('\n').filter((line) => !line.includes('excubitor.http')).slice(-15).join('\n')}`);
} finally {
  await Promise.all(sites.map(stop));
  cernere?.close();
  if (values.keep) {
    for (const one of sites) writeFileSync(join(base, `${one.name}.log`), one.output);
    console.log(`kept: ${base}`);
  } else rmSync(base, { recursive: true, force: true });
}
process.exit(failed === 0 ? 0 : 1);
