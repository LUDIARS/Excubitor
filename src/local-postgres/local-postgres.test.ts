import { createHash, createHmac, pbkdf2Sync } from 'node:crypto';
import { mkdir, mkdtemp, readFile, rm, writeFile } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { afterEach, beforeEach, describe, expect, it } from 'vitest';
import { createKeyStore } from '../vault/keystore.js';
import { Vault } from '../vault/vault.js';
import { INCLUDE_LINE, LOG_SETTINGS, buildClusterConfig, initdbArgs, renderPgHba } from './cluster-config.js';
import { databaseUrl, generatePassword, pgpassLine } from './credentials.js';
import { ensurePostgresInstalled } from './install.js';
import { pgLocalPaths, type PgLocalPaths } from './paths.js';
import { buildProvisionPlan } from './provision-plan.js';
import { INSTALL_MARKER, POSTGRES_RELEASE } from './release.js';
import { passwordScript, structureScript } from './role-sql.js';
import { ROLES, ROLE_LIST_ENTRY } from './roles.js';
import { buildLocalPostgresRouter } from './router.js';
import { programEnv, sqlstateOnly, type runInitdb, type runPsqlScript } from './runners.js';
import { scramVerifier } from './scram.js';
import { LocalPostgresSetup, pendingEntry } from './setup.js';
import { grantServiceControl, parseServiceState } from './windows-service.js';

let dir: string;

beforeEach(async () => {
  dir = await mkdtemp(join(tmpdir(), 'ex-pg-local-'));
});

afterEach(async () => {
  await rm(dir, { recursive: true, force: true });
});

describe('ensurePostgresInstalled', () => {
  const fakeExtract = async (_archive: string, dest: string) => {
    const bin = join(dest, POSTGRES_RELEASE.binDir);
    await mkdir(bin, { recursive: true });
    for (const tool of POSTGRES_RELEASE.tools) await writeFile(join(bin, tool), 'x');
  };

  it('extracts only after the SHA-256 matches and is idempotent', async () => {
    const installDir = join(dir, 'bin', POSTGRES_RELEASE.version);
    let downloads = 0;
    const options = {
      installDir,
      download: async (_url: string, dest: string) => { downloads += 1; await writeFile(dest, 'zip'); },
      digest: async () => POSTGRES_RELEASE.sha256,
      extract: fakeExtract,
    };
    expect((await ensurePostgresInstalled(options)).status).toBe('installed');
    const marker = JSON.parse(await readFile(join(installDir, INSTALL_MARKER), 'utf8'));
    expect(marker).toMatchObject({ version: POSTGRES_RELEASE.version, sha256: POSTGRES_RELEASE.sha256 });
    expect((await ensurePostgresInstalled(options)).status).toBe('skipped');
    expect(downloads).toBe(1);
  });

  it('refuses a download whose SHA-256 differs and extracts nothing', async () => {
    const installDir = join(dir, 'bin', POSTGRES_RELEASE.version);
    let extracted = false;
    await expect(ensurePostgresInstalled({
      installDir,
      download: async (_url, dest) => { await writeFile(dest, 'tampered'); },
      digest: async () => '0'.repeat(64),
      extract: async () => { extracted = true; },
    })).rejects.toThrow(/SHA-256 mismatch/);
    expect(extracted).toBe(false);
    await expect(readFile(join(installDir, INSTALL_MARKER))).rejects.toThrow();
  });

  it('pins a version, an https URL and a SHA-256', () => {
    expect(POSTGRES_RELEASE.url.startsWith('https://')).toBe(true);
    expect(POSTGRES_RELEASE.url.endsWith(POSTGRES_RELEASE.asset)).toBe(true);
    expect(POSTGRES_RELEASE.sha256).toMatch(/^[0-9a-f]{64}$/);
  });
});

describe('paths', () => {
  it('defaults under ProgramData and honours the override', () => {
    expect(pgLocalPaths({ ProgramData: 'C:\\PD' }).dataDir).toBe(join('C:\\PD', 'LUDIARS', 'pg-local', 'data'));
    expect(pgLocalPaths({ EXCUBITOR_PG_LOCAL_ROOT: dir }).binDir).toBe(join(dir, 'bin', POSTGRES_RELEASE.version, 'pgsql', 'bin'));
  });
});

describe('cluster config', () => {
  it('keeps statements, parameters and values out of the server log', () => {
    const { settings, conf } = buildClusterConfig(5999);
    expect(settings).toMatchObject({
      listen_addresses: "'127.0.0.1'",
      port: '5999',
      password_encryption: "'scram-sha-256'",
      wal_recycle: 'off',
      max_wal_size: "'256MB'",
      idle_in_transaction_session_timeout: "'60s'",
      log_statement: "'none'",
      log_min_duration_statement: '-1',
      log_parameter_max_length: '0',
      log_parameter_max_length_on_error: '0',
      log_min_error_statement: "'panic'",
      log_min_messages: "'log'",
      log_truncate_on_rotation: 'on',
      log_filename: "'postgresql-%a.log'",
    });
    for (const [key, value] of Object.entries(LOG_SETTINGS)) expect(conf).toContain(`${key} = ${value}`);
  });

  it('allows loopback SCRAM only', () => {
    const lines = renderPgHba().split('\n').filter((line) => line && !line.startsWith('#'));
    expect(lines).toEqual([
      'host    all       all   127.0.0.1/32   scram-sha-256',
      'host    all       all   ::1/128        scram-sha-256',
    ]);
  });

  it('needs a port from the catalog', () => {
    expect(() => buildClusterConfig(0)).toThrow(/catalog/);
    expect(() => buildClusterConfig(Number.NaN)).toThrow(/catalog/);
  });

  it('runs initdb with builtin C.UTF-8 and the password from a file only', () => {
    const args = initdbArgs('D:\\data', 'C:\\secret\\pw', 'postgres');
    expect(args).toEqual(expect.arrayContaining(['--locale-provider=builtin', '--builtin-locale=C.UTF-8', '--auth=scram-sha-256', '--pwfile=C:\\secret\\pw']));
    expect(INCLUDE_LINE).toBe("include = 'ludiars.conf'");
  });
});

describe('scram verifier', () => {
  it('matches RFC 7677 key derivation and refuses weak passwords', () => {
    const salt = Buffer.alloc(16, 7);
    const password = 'a'.repeat(20);
    const verifier = scramVerifier(password, { salt, iterations: 4096 });
    const salted = pbkdf2Sync(password, salt, 4096, 32, 'sha256');
    const stored = createHash('sha256').update(createHmac('sha256', salted).update('Client Key').digest()).digest('base64');
    expect(verifier).toBe(`SCRAM-SHA-256$4096:${salt.toString('base64')}$${stored}:${createHmac('sha256', salted).update('Server Key').digest('base64')}`);
    expect(() => scramVerifier('short')).toThrow();
    expect(() => scramVerifier('has space but long enough')).toThrow();
  });

  it('accepts generated passwords', () => {
    const password = generatePassword();
    expect(password).toMatch(/^[A-Za-z0-9_-]{43}$/);
    expect(scramVerifier(password)).toMatch(/^SCRAM-SHA-256\$4096:/);
  });
});

describe('role SQL', () => {
  it('creates roles without superuser rights and keeps PUBLIC out of every database', () => {
    const script = structureScript();
    expect(script).not.toMatch(/CREATE ROLE postgres/);
    expect(script).not.toMatch(/pgweb/);
    for (const role of ROLES.filter((r) => !r.superuser)) {
      expect(script).toContain(`ALTER ROLE ${role.name} LOGIN NOSUPERUSER NOCREATEDB NOCREATEROLE NOREPLICATION NOBYPASSRLS INHERIT;`);
    }
    expect(script).toContain('GRANT pg_read_all_data TO backup_reader;');
    expect(script).toContain('GRANT pg_checkpoint TO db_maintainer;');
    expect(script).toContain("LOCALE_PROVIDER builtin BUILTIN_LOCALE ''C.UTF-8''");
    expect(script).toContain('\\gexec');
    for (const database of ['concordia', 'revisor', 'postgres']) {
      expect(script).toContain(`REVOKE CONNECT, TEMPORARY ON DATABASE ${database} FROM PUBLIC;`);
    }
  });

  it('sets passwords as verifiers, never in plain text', () => {
    const password = generatePassword();
    const script = passwordScript(new Map([['revisor_app', password]]));
    expect(script).toMatch(/^ALTER ROLE revisor_app PASSWORD 'SCRAM-SHA-256\$4096:/);
    expect(script).not.toContain(password);
  });
});

describe('credentials', () => {
  it('builds loopback URLs and escapes pgpass fields', () => {
    expect(databaseUrl('concordia_app', 'p@ss/word', 5999, 'concordia')).toBe('postgres://concordia_app:p%40ss%2Fword@127.0.0.1:5999/concordia');
    expect(() => databaseUrl('r', 'p', 0, 'd')).toThrow(/catalog/);
    expect(pgpassLine('postgres', 'a:b\\c', 5999)).toBe('127.0.0.1:5999:*:postgres:a\\:b\\\\c\n');
  });

  it('passes on no environment beyond what Windows programs need', () => {
    expect(programEnv({ PATH: 'p', SystemRoot: 'C:\\Windows', CF_API_TOKEN: 'x', PG_LOCAL_POSTGRES_PASSWORD: 'y' })).toEqual({ PATH: 'p', SystemRoot: 'C:\\Windows' });
  });

  it('reports psql failures as SQLSTATE only', () => {
    expect(sqlstateOnly('psql:C:/x.sql:3: ERROR:  22P02\n')).toBe('SQLSTATE 22P02');
    expect(sqlstateOnly('psql: error: connection to server at "127.0.0.1", port 1 failed: FATAL:  password authentication failed for user "postgres"')).toBe('password authentication failed');
    expect(sqlstateOnly('something "secret value" happened')).toBe('see psql exit code');
  });
});

describe('windows service', () => {
  it('reads the state number from sc query', () => {
    expect(parseServiceState('SERVICE_NAME: x\n        STATE              : 4  RUNNING\n')).toBe('running');
    expect(parseServiceState('        STATE              : 1  STOPPED\n')).toBe('stopped');
    expect(parseServiceState('nothing')).toBeUndefined();
  });

  it('adds the worker control ACE to the DACL once', () => {
    const sddl = 'D:(A;;CCLCSWRPWPDTLOCRRC;;;SY)(A;;CCDCLCSWRPWPDTLOCRSDRCWDWO;;;BA)S:(AU;FA;CCDCLCSWRPWPDTLOCRSDRCWDWO;;;WD)';
    const granted = grantServiceControl(sddl, 'S-1-5-21-1-2-3-1001');
    expect(granted).toBe('D:(A;;CCLCSWRPWPDTLOCRRC;;;SY)(A;;CCDCLCSWRPWPDTLOCRSDRCWDWO;;;BA)(A;;LCRPWPLORC;;;S-1-5-21-1-2-3-1001)S:(AU;FA;CCDCLCSWRPWPDTLOCRSDRCWDWO;;;WD)');
    expect(grantServiceControl(granted, 'S-1-5-21-1-2-3-1001')).toBe(granted);
    expect(() => grantServiceControl(sddl, 'Everyone')).toThrow();
  });

  it('plans the service account, the data ACL and the worker rights', () => {
    const plan = buildProvisionPlan({ pgCtl: 'C:\\pg\\pg_ctl.exe', installRoot: 'C:\\root\\bin', dataDir: 'C:\\root\\data', workerSid: 'S-1-5-21-1-2-3-1001' });
    expect(plan[0]!.args).toEqual(['register', '-N', 'ludiars-pg-local', '-U', 'NT SERVICE\\ludiars-pg-local', '-D', 'C:\\root\\data', '-S', 'demand']);
    const flat = plan.map((step) => step.args.join(' ')).join('\n');
    expect(flat).toContain('C:\\root\\data /inheritance:r /grant:r NT SERVICE\\ludiars-pg-local:(OI)(CI)F *S-1-5-18:(OI)(CI)F *S-1-5-32-544:(OI)(CI)F');
    expect(flat).toContain('C:\\root\\data /remove:g *S-1-5-21-1-2-3-1001');
    expect(flat).toContain('C:\\root\\data /setowner *S-1-5-32-544');
    expect(plan.at(-1)).toEqual({ label: expect.any(String), command: 'sdset', args: ['ludiars-pg-local', 'S-1-5-21-1-2-3-1001'] });
    expect(buildProvisionPlan({ pgCtl: 'x', installRoot: 'y', dataDir: 'z', workerSid: 'S-1-5-21-9', serviceExists: true })[0]!.command).toBe('icacls.exe');
  });
});

describe('LocalPostgresSetup', () => {
  const PORT = 5999;
  let vault: Vault;
  let paths: PgLocalPaths;
  let scripts: { script: string; password: string; singleTransaction?: boolean }[];
  let dbPasswords: Map<string, string>;
  let failNextPasswordScript: boolean;

  /** A fake server: remembers each role's password from the verifier it receives. */
  const psql: typeof runPsqlScript = async (context) => {
    scripts.push({ script: context.script, password: context.password, singleTransaction: context.singleTransaction });
    if (!matches('postgres', context.password)) throw new Error('psql failed (exit 2): password authentication failed');
    if (context.singleTransaction) {
      if (failNextPasswordScript) {
        failNextPasswordScript = false;
        throw new Error('psql failed (exit 3): SQLSTATE 42704');
      }
      for (const match of context.script.matchAll(/ALTER ROLE (\w+) PASSWORD '([^']+)'/g)) dbPasswords.set(match[1]!, match[2]!);
    }
  };
  const initdb: typeof runInitdb = async (context) => {
    expect((await vault.valuesOf(['PG_LOCAL_POSTGRES_PASSWORD'])).PG_LOCAL_POSTGRES_PASSWORD).toBe(context.password);
    await mkdir(context.dataDir, { recursive: true });
    await writeFile(join(context.dataDir, 'PG_VERSION'), '18\n');
    await writeFile(join(context.dataDir, 'postgresql.conf'), '# defaults\n');
    dbPasswords.set('postgres', context.password);
  };
  /** The verifier the fake server stores matches only the password it was made from. */
  const matches = (role: string, password: string) => {
    const verifier = dbPasswords.get(role);
    if (!verifier?.startsWith('SCRAM-SHA-256$')) return verifier === password;
    const [, rest] = verifier.split('$');
    const [iterations, salt] = rest!.split(':');
    return scramVerifier(password, { salt: Buffer.from(salt!, 'base64'), iterations: Number(iterations) }) === verifier;
  };

  const makeSetup = () => new LocalPostgresSetup({ vault: () => vault, port: () => PORT, paths, initdb, psql });

  beforeEach(async () => {
    vault = new Vault({ dir: join(dir, 'vault'), keyStore: createKeyStore(join(dir, 'vault'), 'linux') });
    paths = pgLocalPaths({ EXCUBITOR_PG_LOCAL_ROOT: join(dir, 'pg') });
    await mkdir(paths.binDir, { recursive: true });
    await writeFile(join(paths.binDir, 'initdb.exe'), 'x');
    scripts = [];
    dbPasswords = new Map();
    failNextPasswordScript = false;
  });

  it('initializes with a generated superuser password saved to Vault first, and writes the settings', async () => {
    const setup = makeSetup();
    expect(await setup.initialize()).toEqual({ status: 'initialized' });
    const password = (await vault.valuesOf(['PG_LOCAL_POSTGRES_PASSWORD'])).PG_LOCAL_POSTGRES_PASSWORD!;
    expect(password).toMatch(/^[A-Za-z0-9_-]{43}$/);
    expect(await readFile(join(paths.dataDir, 'ludiars.conf'), 'utf8')).toContain(`port = ${PORT}`);
    expect(await readFile(join(paths.dataDir, 'postgresql.conf'), 'utf8')).toContain(INCLUDE_LINE);
    const roleList = (await vault.sharedEntries(ROLE_LIST_ENTRY))[0]!;
    expect(JSON.parse(roleList.value).map((r: { role: string }) => r.role)).toEqual(['postgres', 'concordia_app', 'revisor_app', 'backup_reader', 'db_maintainer']);
    expect(roleList.value).not.toContain(password);

    expect(await setup.initialize()).toEqual({ status: 'configured' });
    expect((await vault.valuesOf(['PG_LOCAL_POSTGRES_PASSWORD'])).PG_LOCAL_POSTGRES_PASSWORD).toBe(password);
    const postgresConf = await readFile(join(paths.dataDir, 'postgresql.conf'), 'utf8');
    expect(postgresConf.split(INCLUDE_LINE).length).toBe(2);
  });

  it('refuses a data folder with files but no cluster, and a missing catalog port', async () => {
    await expect(new LocalPostgresSetup({ vault: () => vault, port: () => undefined, paths, initdb, psql }).initialize()).rejects.toThrow(/pg-local has no port/);
    await mkdir(paths.dataDir, { recursive: true });
    await writeFile(join(paths.dataDir, 'stray'), 'x');
    await expect(makeSetup().initialize()).rejects.toThrow(/not empty/);
  });

  it('generates every role password into Vault, builds the URLs and binds them to the services', async () => {
    const setup = makeSetup();
    await setup.initialize();
    vault.setBindings('concordia', ['DISCORD_TOKEN']);
    const result = await setup.applyRoles();
    expect(result.passwords_set.sort()).toEqual(['backup_reader', 'concordia_app', 'db_maintainer', 'revisor_app']);
    expect(result.restart).toEqual(['concordia', 'pg-backup', 'revisor']);
    expect(scripts[0]!.singleTransaction).toBe(false);
    expect(scripts[1]!.singleTransaction).toBe(true);

    const values = await vault.valuesOf(['PG_LOCAL_CONCORDIA_APP_PASSWORD', 'CONCORDIA_DATABASE_URL', 'REVISOR_DATABASE_URL', 'PG_LOCAL_REVISOR_APP_PASSWORD']);
    expect(values.CONCORDIA_DATABASE_URL).toBe(`postgres://concordia_app:${values.PG_LOCAL_CONCORDIA_APP_PASSWORD}@127.0.0.1:${PORT}/concordia`);
    expect(values.REVISOR_DATABASE_URL).toBe(`postgres://revisor_app:${values.PG_LOCAL_REVISOR_APP_PASSWORD}@127.0.0.1:${PORT}/revisor`);
    expect(vault.bindingsFor('concordia')).toEqual(['CONCORDIA_DATABASE_URL', 'DISCORD_TOKEN']);
    expect(vault.bindingsFor('revisor')).toEqual(['REVISOR_DATABASE_URL']);
    expect(vault.bindingsFor('pg-backup')).toEqual(['PG_LOCAL_BACKUP_READER_URL']);
    expect(matches('concordia_app', values.PG_LOCAL_CONCORDIA_APP_PASSWORD!)).toBe(true);
    for (const { script } of scripts) {
      for (const value of Object.values(values)) expect(script).not.toContain(value);
    }
    const status = await setup.status();
    expect(JSON.stringify(status)).not.toContain(values.PG_LOCAL_CONCORDIA_APP_PASSWORD!);
    expect(status.entries.every((entry) => entry.set)).toBe(true);

    // Idempotent: nothing new, nobody to restart.
    expect(await setup.applyRoles()).toEqual({ passwords_set: [], restart: [] });
  });

  it('on a site that takes a service from the head office, adds the URL as a site override instead of a local binding', async () => {
    const setup = makeSetup();
    await setup.initialize();
    vault.setSourcePeer('hq');
    vault.setBindings('revisor', ['GITHUB_APP_ID']);
    await setup.applyRoles();
    expect(vault.bindingsFor('concordia')).toEqual([]);
    expect(vault.status().overrides.concordia?.map((item) => item.name)).toEqual(['CONCORDIA_DATABASE_URL']);
    // A service already resolved locally keeps its local binding.
    expect(vault.bindingsFor('revisor')).toEqual(['GITHUB_APP_ID', 'REVISOR_DATABASE_URL']);
    expect(vault.status().overrides.revisor).toBeUndefined();
  });

  it('rotates a password (the superuser too) and keeps the old one when the server refuses', async () => {
    const setup = makeSetup();
    await setup.initialize();
    await setup.applyRoles();
    const before = await vault.valuesOf(['PG_LOCAL_REVISOR_APP_PASSWORD', 'PG_LOCAL_POSTGRES_PASSWORD', 'REVISOR_DATABASE_URL']);

    failNextPasswordScript = true;
    await expect(setup.applyRoles({ rotate: ['revisor_app'] })).rejects.toThrow(/SQLSTATE 42704/);
    const kept = await vault.valuesOf(['PG_LOCAL_REVISOR_APP_PASSWORD', 'PG_LOCAL_REVISOR_APP_PASSWORD_PENDING']);
    expect(kept).toEqual({ PG_LOCAL_REVISOR_APP_PASSWORD: before.PG_LOCAL_REVISOR_APP_PASSWORD });

    const rotated = await setup.applyRoles({ rotate: ['revisor_app', 'postgres'] });
    expect(rotated.passwords_set.sort()).toEqual(['postgres', 'revisor_app']);
    expect(rotated.restart).toEqual(['revisor']);
    const after = await vault.valuesOf(['PG_LOCAL_REVISOR_APP_PASSWORD', 'PG_LOCAL_POSTGRES_PASSWORD', 'REVISOR_DATABASE_URL']);
    expect(after.PG_LOCAL_REVISOR_APP_PASSWORD).not.toBe(before.PG_LOCAL_REVISOR_APP_PASSWORD);
    expect(after.PG_LOCAL_POSTGRES_PASSWORD).not.toBe(before.PG_LOCAL_POSTGRES_PASSWORD);
    expect(after.REVISOR_DATABASE_URL).toContain(after.PG_LOCAL_REVISOR_APP_PASSWORD);
    expect(matches('revisor_app', after.PG_LOCAL_REVISOR_APP_PASSWORD!)).toBe(true);
    expect(matches('postgres', after.PG_LOCAL_POSTGRES_PASSWORD!)).toBe(true);
    expect(matches('postgres', before.PG_LOCAL_POSTGRES_PASSWORD!)).toBe(false);
    await expect(setup.applyRoles({ rotate: ['pgweb_reader'] })).rejects.toThrow(/unknown role/);
  });

  it('recovers when a rotation stopped after the server changed but before Vault was promoted', async () => {
    const setup = makeSetup();
    await setup.initialize();
    await setup.applyRoles();
    const superuser = ROLES[0]!;
    // Simulate: the pending superuser password is already in force on the server.
    const next = generatePassword();
    await vault.setEntry(pendingEntry(superuser), next);
    dbPasswords.set('postgres', scramVerifier(next));
    const result = await setup.applyRoles();
    expect(result.passwords_set).toEqual(['postgres']);
    expect((await vault.valuesOf(['PG_LOCAL_POSTGRES_PASSWORD'])).PG_LOCAL_POSTGRES_PASSWORD).toBe(next);
    expect(await vault.valuesOf([pendingEntry(superuser)])).toEqual({});
  });
});

describe('local-postgres router', () => {
  it('runs one operation at a time and validates rotate', async () => {
    let release!: () => void;
    const setup = {
      status: async () => ({ installed: true, cluster: true, port: 5999, entries: [] }),
      initialize: () => new Promise((done) => { release = () => done({ status: 'configured' }); }),
      applyRoles: async () => ({ passwords_set: [], restart: [] }),
    } as unknown as LocalPostgresSetup;
    const app = buildLocalPostgresRouter(() => setup);
    const first = app.request('/api/v1/local-postgres/initialize', { method: 'POST' });
    await new Promise((done) => setTimeout(done, 10));
    expect((await app.request('/api/v1/local-postgres/roles', { method: 'POST' })).status).toBe(409);
    release();
    expect(await (await first).json()).toEqual({ status: 'configured' });
    const bad = await app.request('/api/v1/local-postgres/roles', { method: 'POST', headers: { 'content-type': 'application/json' }, body: JSON.stringify({ rotate: ['pgweb_reader'] }) });
    expect(bad.status).toBe(400);
    const ok = await app.request('/api/v1/local-postgres/roles', { method: 'POST', headers: { 'content-type': 'application/json' }, body: JSON.stringify({ rotate: ['postgres'] }) });
    expect(ok.status).toBe(200);
  });
});
