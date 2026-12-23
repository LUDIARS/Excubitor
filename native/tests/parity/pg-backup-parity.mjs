// pg-local's backups (stage 6f): excubitor-backend + ex-native against Node, with a real PostgreSQL (support/postgres.mjs says which and how).
// Both take generations, each restores the other's, and what goes wrong is told in the same words.
//   npm run build; node native/tests/parity/pg-backup-parity.mjs [--keep] [--only word]
import { cpSync, existsSync, mkdirSync, readFileSync, readdirSync, rmSync, truncateSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import { catalogEntry, cli, closeAll, dataOf, installPostgres, proxyPostgres, query, service, startPostgres, stopPostgres, urlOf, vaultOf, vaultValues } from './support/postgres.mjs';
import { JSON_TYPE, call, compare, freePort, run } from './support/two-sites.mjs';

const KEY = 'PG_BACKUP_ENCRYPTION_KEY';
const PREVIOUS = 'PG_BACKUP_ENCRYPTION_KEY_PREVIOUS';
const READER = 'PG_LOCAL_BACKUP_READER_URL';
const CANARY = 'backup-canary-5c1e';
/** A zone in which it is about noon, away from the hours in which no backup is taken. */
const offset = (12 - new Date().getUTCHours() + 24) % 24;
const NOON = offset === 0 ? 'Etc/GMT' : offset <= 12 ? `Etc/GMT-${offset}` : `Etc/GMT+${24 - offset}`;

/** Without what differs between two runs. */
const masked = (value) => {
  const text = typeof value === 'string' ? value : value?.toJSON ? value.toJSON() : JSON.stringify(value);
  return text.replace(/\d{8}T\d{6}Z/g, '<stamp>').replace(/_(drill|restore|replaced)_\d{14}/g, '_$1_<at>').replace(/"(keyId|key_id|sha256)": ?"[0-9a-f]+"/g, '"$1":"<hex>"').replace(/"bytes": ?\d+/g, '"bytes":0')
    .replace(/ \d+ bytes/g, ' 0 bytes').replace(/\(key [0-9a-f]{16}\)/g, '(key <hex>)').replace(/20\d\d-\d\d-\d\dT[\d:.]+Z/g, '<time>').replace(/--snapshot=[0-9A-F-]+/g, '--snapshot=<id>');
};
const same = (name, look) => compare(name, async (site) => masked(await look(site)));
/** A file whose first piece will not do: Node's pg_restore waits for ever (and every later operation is refused as busy), the exe tells why. */
const nativeOnly = (name, expected, look) => compare(name, async (site) => (site.name === 'node' ? expected : masked(await look(site))));
const failedWith = (message) => `500 application/json {"error":"failed","message":"${message}"}`;
const post = (path, body = {}) => (site) => call(site.port, { method: 'POST', path: `/api/v1/pg-backup${path}`, headers: JSON_TYPE, body: typeof body === 'string' ? body : JSON.stringify(typeof body === 'function' ? body(site) : body) });
const status = (site) => call(site.port, { path: '/api/v1/pg-backup' });
const root = (site) => join(site.base, 'pg-backup');
const generations = (site) => { const dir = join(root(site), 'generations'); return existsSync(dir) ? readdirSync(dir).sort() : []; };
const generation = (site, stamp) => join(root(site), 'generations', stamp);
const backup = async (site, env = {}, word = 'generation 2') => {
  const one = service(site, 'pg-backup', { TZ: NOON, ...await vaultValues(site, [KEY, READER]), ...env });
  const text = await one.says(word);
  one.child.kill('SIGKILL');
  await one.ended;
  return text;
};

await run('pg-backup', async (sites) => {
  for (const site of sites) {
    site.dbPort = await freePort();
    site.realPort = await freePort();
    site.port = await freePort();
    site.vault = join(site.base, 'home', 'vault');
    await site.build({
      services: catalogEntry('pg-local', site.dbPort) + catalogEntry('pg-backup', 0, "    env:\n      PG_BACKUP_RETENTION_DAYS: '5'\n") + catalogEntry('concordia', 1) + catalogEntry('revisor', 2),
      env: { EXCUBITOR_PG_LOCAL_ROOT: join(site.base, 'pg-local'), EXCUBITOR_PG_BACKUP_ROOT: root(site), EXCUBITOR_VAULT_DIR: site.vault },
      words: [[site.dbPort, '<db>'], [site.realPort, '<real>']],
    });
    installPostgres(site);
  }
  await Promise.all(sites.map((site) => site.start()));
  const admin = (site, role, database) => urlOf(site, site.realPort, role, database);
  const sql = async (site, text, database = 'postgres', role = 'postgres') => query(site, await admin(site, role, database), text);

  await same('status before anything', status);
  await same('a drill without a key', post('/drill'));
  for (const [path, bodies] of Object.entries({
    '/key': [{ rotate: 'x' }, { more: 1 }, '['],
    '/drill': [{ generation: 'x' }, { database: 'postgres' }, { more: 1 }],
    '/restore': [{}, { database: 'x' }, { database: 'concordia', generation: '2026' }],
    '/restore/concordia_restore_20260101000000/step': [{}, { step: 'A B' }],
    '/restore/Concordia/publish': [{}],
    '/restore/concordia_restore_20260101000000/publish': [{}],
    '/restore/concordia_restore_20260101000000/discard': [{}],
    '/restore/concordia_restore_20260101000000/other': [{}],
  })) for (const body of bodies) await same(`${path} ${JSON.stringify(body)}`, post(path, body));
  await same('the key before the roles', post('/key'));
  await same('the job without an address', async (site) => { const one = service(site, 'pg-backup', await vaultValues(site, [KEY])); return `${await one.ended} ${one.text}`; });
  await same('a restore without a generation', post('/restore', { database: 'concordia' }));

  for (const site of sites) {
    await call(site.port, { method: 'POST', path: '/api/v1/local-postgres/initialize', headers: JSON_TYPE, body: '{}' });
    proxyPostgres(site, site.dbPort, site.realPort);
    startPostgres(site);
    const roles = await call(site.port, { method: 'POST', path: '/api/v1/local-postgres/roles', headers: JSON_TYPE, body: '{}' });
    if (roles.status !== 200) throw new Error(roles.body);
    const filled = await sql(site, `CREATE TABLE chat_messages (id int PRIMARY KEY, body text); INSERT INTO chat_messages SELECT g, '${CANARY}' FROM generate_series(1, 25) g;
      CREATE TABLE transcript_logs (id int, body text); INSERT INTO transcript_logs SELECT g, '${CANARY}' FROM generate_series(1, 40) g;
      CREATE TABLE session_stats (id int, ts date) PARTITION BY RANGE (ts);
      CREATE TABLE session_stats_2026 PARTITION OF session_stats FOR VALUES FROM ('2026-01-01') TO ('2027-01-01'); INSERT INTO session_stats VALUES (1, '2026-12-09');
      CREATE SCHEMA "Odd ""one"; CREATE TABLE "Odd ""one"."日本 table" (x int); INSERT INTO "Odd ""one"."日本 table" VALUES (1), (2);
      CREATE TABLE noise (b bytea); INSERT INTO noise SELECT decode(md5(g::text) || md5((g + 1)::text) || md5((g + 2)::text), 'hex') FROM generate_series(1, 60000) g;`, 'concordia', 'concordia_app');
    if (filled) throw new Error(filled);
    await sql(site, 'CREATE TABLE jobs (id int); INSERT INTO jobs SELECT generate_series(1, 7)', 'revisor', 'revisor_app');
  }
  await same('the key', (site) => cli(site, ['pg-backup', 'key']));
  await same('the key again', post('/key'));

  for (const [name, env] of Object.entries({ 'too long': { PG_BACKUP_RETENTION_DAYS: '40' }, 'shorter period': { PG_BACKUP_RETENTION_DAYS: '10', CONCORDIA_PURGE_AFTER_DAYS: '7' }, 'bad days': { PG_BACKUP_RETENTION_DAYS: '0' }, 'bad period': { CONCORDIA_PURGE_AFTER_DAYS: 'x' }, 'in the sweep': { PG_BACKUP_AT: '01:30' }, 'bad time': { PG_BACKUP_AT: '3:30' }, 'bad key': { [KEY]: 'short' }, 'other role': { [READER]: 'postgres://postgres:x@127.0.0.1:5/postgres' }, 'other machine': { [READER]: 'postgres://backup_reader:x@example.invalid:5/postgres' }, 'no port': { [READER]: 'postgres://backup_reader:x@127.0.0.1/postgres' }, 'no url': { [READER]: 'x' }, 'http': { [READER]: 'http://backup_reader:x@127.0.0.1:5/' } })) {
    await same(`the job does not start: ${name}`, async (site) => { const one = service(site, 'pg-backup', { ...await vaultValues(site, [KEY, READER]), ...env }); return `${await one.ended} ${one.text}`; });
  }
  await same('a run that cannot sign in', async (site) => backup(site, { [READER]: `postgres://backup_reader:wrong-password@127.0.0.1:${site.dbPort}/postgres` }, 'backup failed'));
  await same('what it leaves', (site) => generations(site).map((stamp) => readdirSync(generation(site, stamp)).map((file) => `${file} ${readFileSync(join(generation(site, stamp), file), 'utf8')}`)));
  await same('status with a failed run', status);
  await same('a failed run counts as the night\'s', async (site) => { const text = await backup(site, {}, 'waiting'); return `${text} ${generations(site).length}`; });
  for (const site of sites) for (const stamp of generations(site)) rmSync(generation(site, stamp), { recursive: true });
  await same('a run', backup);
  const first = new Map(sites.map((site) => [site.name, generations(site)[0]]));
  const own = (site) => first.get(site.name);
  await same('its manifest', (site) => JSON.stringify(JSON.parse(readFileSync(join(generation(site, own(site)), 'manifest.json'), 'utf8'))));
  await compare('nothing readable in it', (site) => readdirSync(generation(site, own(site))).sort().map((file) => `${file} ${readFileSync(join(generation(site, own(site)), file)).includes(CANARY)}`).join('\n'));
  await same('a drill', (site) => cli(site, ['pg-backup', 'drill']));
  await same('a drill of one', post('/drill', { database: 'revisor' }));
  await same('the drill leaves no database', (site) => sql(site, 'SELECT datname FROM pg_database ORDER BY 1'));
  await same('status with a drill', status);

  // Each restores what the other wrote, with the other's key as its previous one.
  const [native, node] = sites;
  const [nativeKey, nodeKey] = await Promise.all(sites.map(async (site) => (await vaultValues(site, [KEY]))[KEY]));
  await vaultOf(native).setEntry(PREVIOUS, nodeKey);
  await vaultOf(node).setEntry(PREVIOUS, nativeKey);
  const borrowed = '20260102T030405Z';
  cpSync(generation(native, own(native)), generation(node, borrowed), { recursive: true });
  cpSync(generation(node, own(node)), generation(native, borrowed), { recursive: true });
  await same('a drill of the other one\'s generation', post('/drill', { generation: borrowed }));
  await same('a second rotation is refused', post('/key', { rotate: true }));
  await same('prune takes the old generation and the key nothing needs', (site) => cli(site, ['pg-backup', 'prune']));
  await nativeOnly('a generation of an unknown key', failedWith('no key in Vault matches this backup (it was written with a key that has been removed)'), async (site) => {
    cpSync(generation(node, own(node)), generation(site, borrowed), { recursive: true });
    const answer = await post('/drill', { generation: borrowed })(site);
    rmSync(generation(site, borrowed), { recursive: true });
    return answer;
  });
  const damaged = '20260103T030405Z';
  for (const [name, change] of Object.entries({
    'a changed byte': (path) => { const bytes = readFileSync(path); bytes[bytes.length >> 1] ^= 1; writeFileSync(path, bytes); },
    'a file cut off': (path) => truncateSync(path, readFileSync(path).length - 5),
    'a file without its last chunk': (path) => { const bytes = readFileSync(path); let at = 32; for (;;) { const next = at + 20 + bytes.readUInt32BE(at); if (next >= bytes.length) break; at = next; } writeFileSync(path, bytes.subarray(0, at)); },
    'more after the end': (path) => writeFileSync(path, Buffer.concat([readFileSync(path), Buffer.from('more')])),
    'something else': (path) => writeFileSync(path, 'x'.repeat(100)),
    'an empty file': (path) => writeFileSync(path, ''),
    'no file': (path) => rmSync(path),
  })) {
    const told = { 'something else': 'not a pg-backup file', 'an empty file': 'not a pg-backup file', 'no file': 'could not read the backup file (ENOENT)' }[name];
    await (told ? (label, look) => nativeOnly(label, `${failedWith(told)}\n`, look) : same)(`restoring ${name}`, async (site) => {
      cpSync(generation(site, own(site)), generation(site, damaged), { recursive: true });
      change(join(generation(site, damaged), 'concordia.dump.enc'));
      const answer = await post('/restore', { database: 'concordia', generation: damaged })(site);
      rmSync(generation(site, damaged), { recursive: true });
      return `${answer.toJSON()}\n${await sql(site, "SELECT datname FROM pg_database WHERE datname LIKE '%restore%'")}`;
    });
  }
  await same('counts that do not match', async (site) => {
    cpSync(generation(site, own(site)), generation(site, damaged), { recursive: true });
    const path = join(generation(site, damaged), 'manifest.json');
    const manifest = JSON.parse(readFileSync(path, 'utf8'));
    manifest.databases[0].tables[0].rows = 99;
    manifest.databases[0].tables.push({ table: 'public.gone', rows: 1 });
    manifest.databases[0].tables = manifest.databases[0].tables.filter((item) => item.table !== 'public.noise');
    writeFileSync(path, JSON.stringify(manifest));
    const answer = await post('/restore', { database: 'concordia', generation: damaged })(site);
    rmSync(generation(site, damaged), { recursive: true });
    const { id } = JSON.parse(answer.body);
    return [answer, await post(`/restore/${id}/publish`)(site), await post(`/restore/${id}/discard`)(site), await post(`/restore/${id}/discard`)(site)].map((item) => item.toJSON()).join('\n');
  });

  for (const site of sites) await sql(site, "INSERT INTO chat_messages VALUES (100, 'after the backup')", 'concordia', 'concordia_app');
  const restored = new Map();
  await same('a restore', async (site) => { const text = await cli(site, ['pg-backup', 'restore', '--database', 'concordia']); restored.set(site.name, JSON.parse(text.slice(2)).id); return text; });
  const id = (site) => restored.get(site.name);
  await same('what is in it', async (site) => [await sql(site, 'SELECT count(*) FROM chat_messages', id(site), 'concordia_app'), await sql(site, 'SELECT count(*) FROM transcript_logs', id(site)), await sql(site, "SELECT schemaname, tablename, tableowner FROM pg_tables WHERE schemaname NOT IN ('pg_catalog', 'information_schema') ORDER BY 1, 2", id(site)), await sql(site, 'SELECT datname, datacl, pg_get_userbyid(datdba) FROM pg_database ORDER BY 1')].join('\n'));
  await same('publishing too early', (site) => cli(site, ['pg-backup', 'publish', id(site)]));
  await same('a step out of turn', (site) => post(`/restore/${id(site)}/step`, { step: 're-erasure' })(site));
  await same('an unknown step', (site) => cli(site, ['pg-backup', 'step', id(site), 'other']));
  await same('the first step', (site) => cli(site, ['pg-backup', 'step', id(site), 'retention-sweep']));
  await same('the first step again', (site) => post(`/restore/${id(site)}/step`, { step: 'retention-sweep' })(site));
  await same('the second step', (site) => post(`/restore/${id(site)}/step`, { step: 're-erasure' })(site));
  await same('publishing while the service is connected', async (site) => {
    const waiting = sql(site, 'SELECT 1', 'postgres');
    await waiting;
    const { spawn } = await import('node:child_process');
    const child = spawn('psql', [await admin(site, 'concordia_app', 'concordia'), '-c', 'SELECT pg_sleep(30)'], { stdio: 'ignore' });
    for (let i = 0; i < 100 && (await sql(site, "SELECT count(*) FROM pg_stat_activity WHERE datname = 'concordia'")) === '0'; i += 1) await new Promise((done) => setTimeout(done, 50));
    const answer = await post(`/restore/${id(site)}/publish`)(site);
    child.kill('SIGKILL');
    await sql(site, "SELECT pg_terminate_backend(pid) FROM pg_stat_activity WHERE datname = 'concordia'");
    for (let i = 0; i < 100 && (await sql(site, "SELECT count(*) FROM pg_stat_activity WHERE datname = 'concordia'")) !== '0'; i += 1) await new Promise((done) => setTimeout(done, 50));
    return answer;
  });
  await same('publishing', (site) => cli(site, ['pg-backup', 'publish', id(site)]));
  await same('publishing again', (site) => cli(site, ['pg-backup', 'publish', id(site)]));
  await same('what is in use now', async (site) => [await sql(site, 'SELECT count(*) FROM chat_messages', 'concordia', 'concordia_app'), await sql(site, 'SELECT datname, datacl, pg_get_userbyid(datdba) FROM pg_database ORDER BY 1')].join('\n'));
  await same('its record', (site) => readdirSync(join(root(site), 'restores')).map((file) => readFileSync(join(root(site), 'restores', file), 'utf8')).join('\n'));
  await same('discarding the replaced one', (site) => cli(site, ['pg-backup', 'discard', id(site)]));
  await same('discarding again', (site) => post(`/restore/${id(site)}/discard`)(site));

  // By age: copies that a crash or an operator left, and files that are none of ours.
  await same('prune by age', async (site) => {
    for (const name of ['concordia_drill_20260101000000', 'revisor_replaced_20260101000000', 'revisor_restore_20260101000000', 'other_restore_20260101000000', 'revisor_restore_20261301000000']) await sql(site, `CREATE DATABASE ${name}`);
    const record = { id: 'revisor_restore_20260101000000', database: 'revisor', generation: '20260101T000000Z', createdAt: '2026-01-01T00:00:00.000Z', state: 'restored', steps: [], countsMatched: true };
    mkdirSync(join(root(site), 'restores'), { recursive: true });
    writeFileSync(join(root(site), 'restores', `${record.id}.json`), JSON.stringify(record));
    writeFileSync(join(root(site), 'restores', 'revisor_restore_20250101000000.json'), JSON.stringify({ ...record, id: 'revisor_restore_20250101000000', state: 'published', replaced: 'revisor_replaced_20260101000000' }));
    writeFileSync(join(root(site), 'restores', 'broken.json'), '{');
    for (const stamp of ['20260101T000000Z', '20260102T000000Z', 'notes', '20269999T000000Z']) mkdirSync(generation(site, stamp), { recursive: true });
    return cli(site, ['pg-backup', 'prune']);
  });
  await same('what is left', async (site) => [generations(site).filter((name) => !/^\d{8}T/.test(name) || name.startsWith('20269')), await sql(site, 'SELECT datname FROM pg_database ORDER BY 1'), (await status(site)).toJSON()].join('\n'));
  await same('the key rotated', post('/key', { rotate: true }));
  await same('status with both keys', status);
  await same('a drill after the rotation', post('/drill'));
  await same('a run after the rotation', async (site) => { rmSync(generation(site, own(site)), { recursive: true }); return `${await backup(site)}\n${(await post('/drill')(site)).toJSON()}`; });
  await same('one that another one holds back', async (site) => {
    for (const stamp of generations(site)) if (/^\d{8}T/.test(stamp)) rmSync(generation(site, stamp), { recursive: true });
    writeFileSync(join(root(site), 'backup.lock'), JSON.stringify({ pid: process.pid, at: Date.now() }));
    const text = await backup(site, {}, 'backup failed');
    writeFileSync(join(root(site), 'backup.lock'), JSON.stringify({ pid: 2 ** 22 + 1, at: Date.now() }));
    return `${text}\n${await backup(site)}\n${existsSync(join(root(site), 'backup.lock'))}`;
  });
  for (const site of sites) stopPostgres(dataOf(site), 'fast');
  await same('a drill without the database', post('/drill'));
  await same('prune without the database', post('/prune'));
  // Each kind of line once: the exe did the restores that Node hangs in too.
  const kinds = (lines) => [...new Set(masked(lines.join('\n')).replace(/;$/gm, '').replace(/SCRAM-SHA-256\$[^']+/g, '<verifier>').split('\n'))].sort().join('\n');
  await compare('what the programs were given', (site) => kinds(readFileSync(site.sqlLog, 'utf8').split('\n').filter((line) => /^(pg_dump|pg_restore|files)/.test(line))));
  await compare('what Excubitor asked itself', (site) => kinds(site.sent.filter((text) => /^(CREATE|ALTER|DROP|GRANT|REVOKE)\b.* DATABASE /.test(text))));
}, closeAll);
