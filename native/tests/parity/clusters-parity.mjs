// The databases of this PC (stage 6f): excubitor-backend + ex-native against Node, with a real PostgreSQL of the machine it runs on.
//   npm run build; node native/tests/parity/clusters-parity.mjs [--keep] [--only word]
// PARITY_PG_BIN: the folder of postgres (/usr/lib/postgresql/16/bin). Linux only, not as root (postgres refuses it). Excubitor's pinned PostgreSQL 18 is a Windows build: here programs with its names call the local
// ones and leave out what an older version does not know (the builtin locale provider, log_connections = ''). Garnet is a small stand-in.
import { execFileSync, spawn } from 'node:child_process';
import { chmodSync, existsSync, mkdirSync, readFileSync, readdirSync, writeFileSync } from 'node:fs';
import { connect } from 'node:net';
import { join } from 'node:path';
import { JSON_TYPE, call, compare, freePort, pause, repo, run, values } from './support/two-sites.mjs';

const pg = process.env.PARITY_PG_BIN ?? '/usr/lib/postgresql/16/bin';
const exe = values.native.replace(/excubitor-backend(\.exe)?$/, 'ex-native$1');
const { Vault } = await import(join(repo, 'dist/vault/vault.js'));
const { POSTGRES_RELEASE } = await import(join(repo, 'dist/local-postgres/release.js')).then((module) => ({ POSTGRES_RELEASE: Object.values(module).find((value) => value?.version) }));
const garnetRelease = await import(join(repo, 'dist/garnet-app/release.js'));
const { INSTALL_MARKER } = garnetRelease;
const releases = Object.values(garnetRelease).filter((value) => value?.required);

const program = (path, text) => { mkdirSync(join(path, '..'), { recursive: true }); writeFileSync(path, text); chmodSync(path, 0o755); };
const shell = (text) => `#!/bin/bash\n${text}\n`;
function installPrograms(site) {
  const bin = join(site.base, 'pg-local', 'bin', POSTGRES_RELEASE.version, 'pgsql', 'bin');
  site.bin = bin;
  clusters.push(join(site.base, 'pg-local', 'data'), join(site.base, 'pg-test', 'data'));
  const log = join(site.base, 'sql.log');
  site.sqlLog = log;
  program(join(bin, 'initdb.exe'), shell(`echo "initdb $*" >> ${log}\nargs=()\nfor a in "$@"; do case "$a" in --locale-provider=*|--builtin-locale=*|--no-instructions) ;; *) args+=("$a");; esac; done\nexec ${pg}/initdb "\${args[@]}"`));
  program(join(bin, 'psql.exe'), shell(`args=(); file=''\nwhile [ $# -gt 0 ]; do if [ "$1" = -f ]; then file="$2"; shift 2; else args+=("$1"); shift; fi; done
echo "psql \${args[*]}" >> ${log}; stat -c 'files %a' "$file" "$PGPASSFILE" >> ${log}; cat "$file" >> ${log}
sed "s/ LOCALE_PROVIDER builtin BUILTIN_LOCALE ''C.UTF-8'' LOCALE ''C''//" "$file" | ${pg}/psql "\${args[@]}" -f -`));
  program(join(bin, 'postgres.exe'), shell(`data=''; prev=''; for a in "$@"; do [ "$prev" = -D ] && data="$a"; prev="$a"; done
echo "postgres $*" >> ${log}
sed "s/^log_connections = ''/log_connections = off/" "$data/ludiars.conf" > "$data/ludiars.run"; sed -i "s/ludiars.conf/ludiars.run/" "$data/postgresql.conf"
exec ${pg}/postgres "$@" -c unix_socket_directories=`));
  program(join(bin, 'pg_ctl.exe'), shell(`echo "pg_ctl $*" >> ${log}\nexec ${pg}/pg_ctl "$@"`));
  const garnet = join(site.base, 'garnet-app', 'bin');
  for (const release of releases) {
    for (const file of release.required) program(join(garnet, release.id, file), 'x');
    writeFileSync(join(garnet, release.id, INSTALL_MARKER), JSON.stringify({ version: release.version, sha256: release.sha256 }));
  }
  const server = releases.find((release) => release.required[0].includes('GarnetServer'));
  program(join(garnet, server.id, server.required[0]), `#!${process.execPath}
const { readFileSync, writeFileSync, statSync } = require('node:fs');
const args = process.argv.slice(2); const of = (name) => args[args.indexOf(name) + 1];
const env = Object.fromEntries(Object.entries(process.env).filter(([name]) => /DOTNET|GARNET|PASSWORD|KVS|EXCUBITOR/.test(name)));
writeFileSync(${JSON.stringify(site.base)} + '/garnet-' + of('--port') + '.json', JSON.stringify({ args: args.map((a, i) => args[i - 1] === '--acl-file' ? '<acl>' : a), cwd: process.cwd(), env, acl: readFileSync(of('--acl-file'), 'utf8'), mode: statSync(of('--acl-file')).mode & 0o777 }));
console.log('stand-in started');
require('node:net').createServer((socket) => { socket.on('data', (data) => { if (String(data) === 'end') process.exit(3); }); }).listen(Number(of('--port')), '127.0.0.1');`);
}

/** The Vault's values, read by Node's code from either installation. */
const vaultValues = async (site, names) => new Vault({ dir: site.vault }).valuesOf(names);
/** Without what was made at random. */
const masked = (text) => text.replace(/SCRAM-SHA-256\$4096:[^']+/g, '<verifier>').replace(/:\/\/([^:]+):[^@]+@/g, '://$1:<password>@').replace(/"[0-9a-f]{64}"|#[0-9a-f]{64}|\b[0-9a-f]{64}\b/g, '<hash>');

const cli = (site, args, more = {}) => new Promise((done) => {
  const [file, first] = site.name === 'native' ? [exe, args.slice(0, 1)] : [process.execPath, [join(repo, 'dist', args[0], 'cli.js')]];
  const child = spawn(file, [...first, ...args.slice(1)], { cwd: site.root, env: { ...site.env, ...more }, stdio: ['ignore', 'pipe', 'pipe'] });
  let text = '';
  for (const stream of [child.stdout, child.stderr]) stream.on('data', (chunk) => { text += chunk; });
  child.once('exit', (code) => done(`${code}\n${text}`));
});
const services = [];
const RUN = { 'garnet-app': 'garnet-app/run.js', 'garnet-test': 'garnet-test/run.js', 'pg-test': 'pg-test/run.js', 'pg-local': 'local-postgres/run-service.js' };
/** What a catalog entry would run, with what Excubitor would give it. */
function service(site, code, more) {
  const [file, args] = site.name === 'native' ? [exe, ['service', code]] : [process.execPath, [join(repo, 'dist', RUN[code])]];
  const child = spawn(file, args, { cwd: site.root, env: { ...site.env, ...more }, stdio: ['ignore', 'pipe', 'pipe'] });
  services.push(child);
  const one = { child, text: '', ended: new Promise((done) => child.once('exit', (code, signal) => done(`${code} ${signal}`))) };
  for (const stream of [child.stdout, child.stderr]) stream.on('data', (chunk) => { one.text += chunk; });
  one.says = async (word) => { for (let i = 0; i < 300 && !one.text.includes(word); i += 1) { if (child.exitCode !== null) break; await pause(100); } return one.text; };
  return one;
}
const query = (site, url, sql) => { try { return execFileSync(`${pg}/psql`, [url, '-X', '-A', '-t', '-w', '-v', 'ON_ERROR_STOP=1', '-c', sql], { encoding: 'utf8', stdio: ['ignore', 'pipe', 'pipe'], env: { PATH: process.env.PATH, PGCONNECT_TIMEOUT: '5' } }).trim(); } catch (error) { return `failed: ${String(error.stderr).split('\n')[0]}`; } };
const ATTRIBUTES = "SELECT rolname, rolsuper, rolcreatedb, rolcreaterole, rolcanlogin, rolreplication, rolbypassrls, rolinherit, ARRAY(SELECT b.rolname FROM pg_auth_members m JOIN pg_roles b ON b.oid = m.roleid WHERE m.member = r.oid ORDER BY 1) FROM pg_roles r WHERE rolname !~ '^pg_' ORDER BY 1";
const DATABASES = "SELECT datname, pg_get_userbyid(datdba), datacl FROM pg_database ORDER BY 1";
const post = (path, body) => (site) => call(site.port, { method: 'POST', path: `/api/v1/${path}`, headers: JSON_TYPE, body: typeof body === 'string' ? body : JSON.stringify(body) });
const get = (path) => (site) => call(site.port, { path: `/api/v1/${path}` });

const clusters = [];
await run('clusters', async (sites) => {
  for (const site of sites) {
    const ports = { local: await freePort(), garnet: await freePort(), test: await freePort(), kvs: await freePort() };
    site.ports = ports;
    site.port = await freePort();
    const entry = (code, port) => `  - code: ${code}\n    name: ${code}\n    runtime: node\n    repo: LUDIARS/Excubitor\n    cwd: \${ARS_ROOT}/Excubitor\n    command: node dist/x.js\n    port: ${port}\n    autostart: false\n`;
    site.vault = join(site.base, 'home', 'vault');
    await site.build({
      services: entry('pg-local', ports.local) + entry('garnet-app', ports.garnet) + entry('pg-test', ports.test) + entry('garnet-test', ports.kvs) + entry('concordia', 1) + entry('revisor', 2),
      env: { EXCUBITOR_PG_LOCAL_ROOT: join(site.base, 'pg-local'), EXCUBITOR_GARNET_APP_ROOT: join(site.base, 'garnet-app'), EXCUBITOR_PG_TEST_ROOT: join(site.base, 'pg-test'), EXCUBITOR_GARNET_TEST_ROOT: join(site.base, 'garnet-test'), EXCUBITOR_VAULT_DIR: site.vault },
      words: Object.entries(ports).map(([name, port]) => [port, `<${name}>`]),
    });
  }
  await Promise.all(sites.map((site) => site.start()));

  await compare('status with nothing installed', get('local-postgres'));
  await compare('garnet status with nothing installed', get('garnet-app'));
  await compare('test clusters status', get('test-clusters'));
  await compare('initialize without the programs', post('local-postgres/initialize', {}));
  for (const site of sites) installPrograms(site);
  await compare('roles before initialize', post('local-postgres/roles', {}));
  await compare('status with the programs', get('local-postgres'));
  for (const [name, body] of Object.entries({ unknown: { rotate: ['x'] }, extra: { more: 1 }, text: { rotate: 'postgres' }, 'no json': '{', list: [], empty: { rotate: [] } })) {
    await compare(`roles with ${name}`, post('local-postgres/roles', body));
    await compare(`users with ${name}`, post('garnet-app/users', name === 'empty' ? { rotate: ['nobody'] } : body));
    await compare(`credentials with ${name}`, post('test-clusters/credentials', name === 'empty' ? { rotate: ['nobody'] } : body));
  }
  await compare('initialize', post('local-postgres/initialize', {}));
  const data = (site) => join(site.base, 'pg-local', 'data');
  const files = (folder) => (site) => ['ludiars.conf', 'pg_hba.conf', 'postgresql.conf'].map((file) => readFileSync(join(folder(site), file), 'utf8')).join('\n---\n');
  await compare('the settings files', files(data));
  await compare('initialize again', post('local-postgres/initialize', {}));
  await compare('the settings files again', files(data));
  await compare('roles while it is not running', post('local-postgres/roles', {}));
  for (const site of sites) {
    execFileSync(join(site.bin, 'pg_ctl.exe'), ['start', '-D', data(site), '-w', '-t', '60', '-p', join(site.bin, 'postgres.exe')], { stdio: 'ignore' });
  }
  await compare('the command: roles', (site) => cli(site, ['local-postgres', 'roles']));
  await compare('roles again', post('local-postgres/roles', {}));
  const admin = async (site, role = 'postgres', database = 'postgres') => {
    const name = `PG_LOCAL_${role.toUpperCase()}_PASSWORD`;
    return `postgres://${role}:${(await vaultValues(site, [name]))[name]}@127.0.0.1:${site.ports.local}/${database}`;
  };
  await compare('role attributes', async (site) => query(site, await admin(site), ATTRIBUTES));
  await compare('databases and who may use them', async (site) => query(site, await admin(site), DATABASES));
  await compare('default privileges', async (site) => query(site, await admin(site, 'postgres', 'concordia'), 'SELECT * FROM pg_default_acl; SELECT nspname, nspacl FROM pg_namespace ORDER BY 1'));
  await compare('each role signs in where it may', async (site) => {
    const lines = [];
    for (const role of ['concordia_app', 'revisor_app', 'backup_reader', 'db_maintainer']) for (const database of ['postgres', 'concordia', 'revisor']) lines.push(`${role} ${database} ${query(site, await admin(site, role, database), 'SELECT 1')}`);
    return lines.join('\n');
  });
  const before = new Map();
  for (const site of sites) before.set(site.name, await admin(site, 'concordia_app', 'concordia'));
  await compare('the command: rotate', (site) => cli(site, ['local-postgres', 'roles', '--rotate', 'concordia_app, postgres']));
  await compare('only the new passwords count', async (site) => [query(site, before.get(site.name), 'SELECT 1'), query(site, await admin(site, 'concordia_app', 'concordia'), 'SELECT 1'), query(site, await admin(site), 'SELECT 1')].join('|'));
  await compare('the command: status', (site) => cli(site, ['local-postgres', 'status']));
  await compare('the command: unknown role', (site) => cli(site, ['local-postgres', 'roles', '--rotate', 'x']));
  for (const args of [[], ['x'], ['service'], ['service', 'x']]) await compare(`the command: ${args.join(' ') || 'nothing'}`, (site) => cli(site, ['local-postgres', ...args]));
  await compare('no server log holds a password', async (site) => { const folder = join(data(site), 'log'); const text = readdirSync(folder).map((file) => readFileSync(join(folder, file), 'utf8')).join(''); return String(text.length > 0 && !text.includes('SCRAM-SHA')); });

  await compare('garnet users', post('garnet-app/users', {}));
  await compare('garnet users again', post('garnet-app/users', {}));
  await compare('the command: garnet rotate', (site) => cli(site, ['garnet-app', 'users', '--rotate', 'concordia_app']));
  await compare('the command: garnet status', (site) => cli(site, ['garnet-app', 'status']));
  await compare('the command: garnet nothing', (site) => cli(site, ['garnet-app']));
  await compare('test credentials', (site) => cli(site, ['test-clusters', 'credentials']));
  await compare('test credentials again', post('test-clusters/credentials', {}));
  await compare('test credentials rotated', post('test-clusters/credentials', { rotate: ['garnet-test'] }));
  await compare('the command: test clusters status', (site) => cli(site, ['test-clusters', 'status']));
  await compare('the command: test clusters nothing', (site) => cli(site, ['test-clusters']));
  await compare('the Vault: names, classes, bindings', get('vault'));
  await compare('the Vault: addresses', async (site) => masked(JSON.stringify(await vaultValues(site, ['CONCORDIA_DATABASE_URL', 'REVISOR_DATABASE_URL', 'CONCORDIA_KVS_URL', 'TEST_DATABASE_URL', 'TEST_KVS_URL', 'PG_LOCAL_ROLES', 'TEST_CLUSTERS_ACCOUNTS', 'GARNET_APP_ACL_HASHES', 'GARNET_TEST_ACL_HASHES', 'PG_TEST_ROLE_VERIFIER']))));

  for (const [code, port, variable, hashes] of [['garnet-app', 'garnet', 'GARNET_APP_PORT', 'GARNET_APP_ACL_HASHES'], ['garnet-test', 'kvs', 'GARNET_TEST_PORT', 'GARNET_TEST_ACL_HASHES']]) {
    await compare(`${code} without a port`, async (site) => { const one = service(site, code, {}); return `${await one.ended} ${one.text}`; });
    await compare(`${code} without hashes`, async (site) => { const one = service(site, code, { [variable]: site.ports[port] }); return `${await one.ended} ${one.text}`; });
    await compare(`${code} runs and ends with its server`, async (site) => {
      const one = service(site, code, { ...await vaultValues(site, [hashes]), [variable]: String(site.ports[port]) });
      const started = await one.says('running on');
      const seen = existsSync(join(site.base, `garnet-${site.ports[port]}.json`)) ? readFileSync(join(site.base, `garnet-${site.ports[port]}.json`), 'utf8') : 'nothing';
      connect(site.ports[port], '127.0.0.1').on('error', () => {}).end('end');
      return masked(`${started.split('\n').sort().join('\n')}\n${seen}\n${await one.ended} ${one.text.split('\n').at(-2)}`);
    });
  }
  const testData = (site) => join(site.base, 'pg-test', 'data');
  await compare('pg-test without its verifier', async (site) => { const one = service(site, 'pg-test', { PG_TEST_PORT: String(site.ports.test) }); return `${await one.ended} ${one.text}`; });
  const running = new Map();
  const startTest = async (site) => {
    const one = service(site, 'pg-test', { ...await vaultValues(site, ['PG_TEST_ROLE_VERIFIER']), PG_TEST_PORT: String(site.ports.test) });
    running.set(site.name, one);
    const text = await one.says('running on');
    return text.split('\n').filter((line) => line.startsWith('[')).join('\n');
  };
  const testUrl = async (site) => (await vaultValues(site, ['TEST_DATABASE_URL'])).TEST_DATABASE_URL;
  await compare('pg-test runs', startTest);
  await compare('its settings', files(testData));
  await compare('its role', async (site) => query(site, await testUrl(site), ATTRIBUTES));
  await compare('what its role may do', async (site) => {
    const url = await testUrl(site);
    return ['CREATE DATABASE one', 'CREATE ROLE x', "SELECT pg_read_file('/etc/passwd')", 'SELECT datname, datacl FROM pg_database ORDER BY 1'].map((sql) => query(site, url, sql)).join('\n');
  });
  await compare('a wrapper that dies leaves a server, and the next start makes a new one', async (site) => {
    const one = running.get(site.name);
    one.child.kill('SIGKILL');
    await one.ended;
    const said = await startTest(site);
    return `${said}\n${query(site, await testUrl(site), 'SELECT datname FROM pg_database ORDER BY 1')}`;
  });
  await compare('pg-test ends when its server does', async (site) => {
    const one = running.get(site.name);
    execFileSync(`${pg}/pg_ctl`, ['stop', '-D', testData(site), '-m', 'fast', '-w'], { stdio: 'ignore' });
    return `${await one.ended} ${one.text.split('\n').filter((line) => line.startsWith('[')).join('\n')}`;
  });
  await compare('what the programs were given', (site) => masked(readFileSync(site.sqlLog, 'utf8')).replace(/(pwfile|script)-?[^ ]*/g, '$1').replace(/--pwfile=[^ ]+/g, '--pwfile'));
  await compare('no secret folder is left', (site) => readdirSync(join(site.base), { recursive: true }).filter((name) => /secret|launch/.test(name) && !/node_modules|dist/.test(name)).join('\n'));
}, () => {
  for (const child of services) if (child.exitCode === null && child.signalCode === null) child.kill('SIGKILL');
  for (const folder of clusters) if (existsSync(join(folder, 'postmaster.pid'))) execFileSync(`${pg}/pg_ctl`, ['stop', '-D', folder, '-m', 'immediate', '-w'], { stdio: 'ignore' });
});
