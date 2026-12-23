// A real PostgreSQL of this machine under the names of Excubitor's pinned Windows build, for clusters-parity.mjs and pg-backup-parity.mjs.
// Linux only, and not as root (postgres refuses it). PARITY_PG_BIN: the folder of postgres (/usr/lib/postgresql/16/bin). What a version before
// 18 does not know is left out: the builtin locale provider and log_connections = ''.
import { execFileSync, spawn } from 'node:child_process';
import { chmodSync, existsSync, mkdirSync, writeFileSync } from 'node:fs';
import { connect, createServer } from 'node:net';
import { join } from 'node:path';
import { pause, repo, values } from './two-sites.mjs';

export const pg = process.env.PARITY_PG_BIN ?? '/usr/lib/postgresql/16/bin';
export const exNative = values.native.replace(/excubitor-backend(\.exe)?$/, 'ex-native$1');
const { Vault } = await import(join(repo, 'dist/vault/vault.js'));
const { version } = Object.values(await import(join(repo, 'dist/local-postgres/release.js'))).find((value) => value?.version);
const LOCALE = " LOCALE_PROVIDER builtin BUILTIN_LOCALE 'C.UTF-8' LOCALE 'C'";

export const program = (path, text) => { mkdirSync(join(path, '..'), { recursive: true }); writeFileSync(path, text); chmodSync(path, 0o755); };
const shell = (text) => `#!/bin/bash\n${text}\n`;
const clusters = [];
export const dataOf = (site) => join(site.base, 'pg-local', 'data');
/** Puts the programs where pg-local expects them (EXCUBITOR_PG_LOCAL_ROOT=<base>/pg-local); site.sqlLog holds what they were given. */
export function installPostgres(site) {
  const bin = join(site.base, 'pg-local', 'bin', version, 'pgsql', 'bin');
  site.bin = bin;
  const log = join(site.base, 'sql.log');
  site.sqlLog = log;
  clusters.push(dataOf(site), join(site.base, 'pg-test', 'data'));
  program(join(bin, 'initdb.exe'), shell(`echo "initdb $*" >> ${log}\nargs=()\nfor a in "$@"; do case "$a" in --locale-provider=*|--builtin-locale=*|--no-instructions) ;; *) args+=("$a");; esac; done\nexec ${pg}/initdb "\${args[@]}"`));
  program(join(bin, 'psql.exe'), shell(`args=(); file=''\nwhile [ $# -gt 0 ]; do if [ "$1" = -f ]; then file="$2"; shift 2; else args+=("$1"); shift; fi; done
echo "psql \${args[*]}" >> ${log}; stat -c 'files %a' "$file" "$PGPASSFILE" >> ${log}; cat "$file" >> ${log}
sed "s/${LOCALE.replaceAll("'", "''")}//" "$file" | ${pg}/psql "\${args[@]}" -f -`));
  program(join(bin, 'postgres.exe'), shell(`data=''; prev=''; for a in "$@"; do [ "$prev" = -D ] && data="$a"; prev="$a"; done
echo "postgres $*" >> ${log}
sed "s/^log_connections = ''/log_connections = off/" "$data/ludiars.conf" > "$data/ludiars.run"; sed -i "s/ludiars.conf/ludiars.run/" "$data/postgresql.conf"
exec ${pg}/postgres "$@" -c unix_socket_directories=${site.realPort ? ` -c port=${site.realPort}` : ''}`));
  program(join(bin, 'pg_ctl.exe'), shell(`echo "pg_ctl $*" >> ${log}\nexec ${pg}/pg_ctl "$@"`));
  for (const tool of ['pg_dump', 'pg_restore']) program(join(bin, `${tool}.exe`), shell(`echo "${tool} $*" >> ${log}; stat -c 'files %a' "$PGPASSFILE" >> ${log}\nexec ${pg}/${tool} "$@"`));
}
export function startPostgres(site) {
  // -w asks on the port of the settings; behind a proxy that one may not answer yet.
  execFileSync(join(site.bin, 'pg_ctl.exe'), ['start', '-D', dataOf(site), '-w', '-t', '60', '-p', join(site.bin, 'postgres.exe')], { stdio: 'ignore' });
}
export const stopPostgres = (folder, mode = 'immediate') => { if (existsSync(join(folder, 'postmaster.pid'))) execFileSync(`${pg}/pg_ctl`, ['stop', '-D', folder, '-m', mode, '-w'], { stdio: 'ignore' }); };

/** Listens on `port` for the server on `to` and takes the locale out of CREATE DATABASE, which Excubitor sends itself. site.sent: what was asked. */
export function proxyPostgres(site, port, to) {
  site.sent = [];
  const server = createServer((client) => {
    const upstream = connect(to, '127.0.0.1');
    for (const [from, other] of [[client, upstream], [upstream, client]]) { from.on('error', () => {}); from.on('close', () => other.destroy()); }
    upstream.pipe(client);
    client.on('data', (data) => {
      const text = data.toString('latin1');
      if (text[0] === 'Q') site.sent.push(text.slice(5).split('\0')[0]);
      if (text[0] !== 'Q' || !text.includes(LOCALE)) return upstream.write(data);
      const sql = Buffer.from(text.slice(5).replace(LOCALE, ''), 'latin1');
      const head = Buffer.alloc(5);
      head.write('Q');
      head.writeUInt32BE(sql.length + 4, 1);
      return upstream.write(Buffer.concat([head, sql]));
    });
  });
  server.listen(port, '127.0.0.1');
  return server;
}

/** The Vault's values, read by Node's code from either installation. */
export const vaultOf = (site) => new Vault({ dir: site.vault });
export const vaultValues = async (site, names) => vaultOf(site).valuesOf(names);
/** Address of a role's database, with its password. */
export async function urlOf(site, port, role = 'postgres', database = 'postgres') {
  const name = `PG_LOCAL_${role.toUpperCase()}_PASSWORD`;
  return `postgres://${role}:${(await vaultValues(site, [name]))[name]}@127.0.0.1:${port}/${database}`;
}
export const query = (site, url, sql) => { try { return execFileSync(`${pg}/psql`, [url, '-X', '-A', '-t', '-q', '-w', '-v', 'ON_ERROR_STOP=1', '-c', sql], { encoding: 'utf8', stdio: ['ignore', 'pipe', 'pipe'], env: { PATH: process.env.PATH, PGCONNECT_TIMEOUT: '5' } }).trim(); } catch (error) { return `failed: ${String(error.stderr).split('\n')[0]}`; } };

/** `npm run <args[0]> -- ...` and the same of ex-native: "code\noutput". */
export const cli = (site, args, more = {}) => new Promise((done) => {
  const [file, first] = site.name === 'native' ? [exNative, args.slice(0, 1)] : [process.execPath, [join(repo, 'dist', args[0], 'cli.js')]];
  const child = spawn(file, [...first, ...args.slice(1)], { cwd: site.root, env: { ...site.env, ...more }, stdio: ['ignore', 'pipe', 'pipe'] });
  let text = '';
  for (const stream of [child.stdout, child.stderr]) stream.on('data', (chunk) => { text += chunk; });
  child.once('exit', (code) => done(`${code}\n${text}`));
});
const services = [];
const RUN = { 'garnet-app': 'garnet-app/run.js', 'garnet-test': 'garnet-test/run.js', 'pg-test': 'pg-test/run.js', 'pg-local': 'local-postgres/run-service.js', 'pg-backup': 'pg-backup/run.js' };
/** What a catalog entry would run, with what Excubitor would give it. */
export function service(site, code, more) {
  const [file, args] = site.name === 'native' ? [exNative, ['service', code]] : [process.execPath, [join(repo, 'dist', RUN[code])]];
  const child = spawn(file, args, { cwd: site.root, env: { ...site.env, ...more }, stdio: ['ignore', 'pipe', 'pipe'] });
  services.push(child);
  const one = { child, text: '', ended: new Promise((done) => child.once('exit', (status, signal) => done(`${status} ${signal}`))) };
  for (const stream of [child.stdout, child.stderr]) stream.on('data', (chunk) => { one.text += chunk; });
  one.says = async (word) => { for (let i = 0; i < 300 && !one.text.includes(word); i += 1) { if (child.exitCode !== null) break; await pause(100); } return one.text; };
  return one;
}
/** Ends every program and server started here. */
export function closeAll() {
  for (const child of services) if (child.exitCode === null && child.signalCode === null) child.kill('SIGKILL');
  for (const folder of clusters) stopPostgres(folder);
}
export const catalogEntry = (code, port, more = '') => `  - code: ${code}\n    name: ${code}\n    runtime: node\n    repo: LUDIARS/Excubitor\n    cwd: \${ARS_ROOT}/Excubitor\n    command: node dist/x.js\n${port ? `    port: ${port}\n` : ''}    autostart: false\n${more}`;
