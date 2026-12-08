import { join } from 'node:path';
import type { Vault } from '../vault/vault.js';
import { assertEmptyOrMissing, exists, hasCluster, writeClusterConfig } from './cluster.js';
import { databaseUrl, generatePassword } from './credentials.js';
import { pgLocalPaths, type PgLocalPaths } from './paths.js';
import { passwordScript, structureScript } from './role-sql.js';
import { ROLES, ROLE_LIST_ENTRY, SUPERUSER, findRole, roleListJson, type RoleDef } from './roles.js';
import { runInitdb, runPsqlScript } from './runners.js';

export interface LocalPostgresDeps {
  vault: () => Vault;
  /** Port of catalog entry pg-local (the single source); undefined when the entry is missing. */
  port: () => number | undefined;
  paths?: PgLocalPaths;
  initdb?: typeof runInitdb;
  psql?: typeof runPsqlScript;
  /** Secret launcher folder override (tests). */
  secretDir?: string;
  env?: NodeJS.ProcessEnv;
}

export interface LocalPostgresStatus {
  installed: boolean;
  /** null: the data folder is limited to the service account (after provision), so it cannot be checked. */
  cluster: boolean | null;
  port: number | null;
  /** Vault entry names and whether each is set; never values. */
  entries: { name: string; set: boolean }[];
}

export interface RolesResult {
  /** Roles whose password was set now (generated). */
  passwords_set: string[];
  /** Services bound to a URL that changed; restart them to reconnect. */
  restart: string[];
}

const superuser = findRole(SUPERUSER);

/**
 * Makes `entry` part of the service's env. A service with local bindings (or on the
 * head office) gets a local binding. On a site whose service is resolved from the
 * head office, a local binding would replace every head-office value, so the entry
 * becomes a site override instead (spec/feature/vault.md, site override).
 */
export function bindToService(vault: Vault, code: string, entry: string): void {
  const bound = vault.bindingsFor(code);
  if (bound.length > 0 || vault.sourcePeerId() === null) {
    if (!bound.includes(entry)) vault.setBindings(code, [...bound, entry]);
    return;
  }
  const overrides = (vault.status().overrides[code] ?? []).map((item) => item.name);
  if (!overrides.includes(entry)) vault.setOverrides(code, [...overrides, entry]);
}

/** Vault secret holding a password that is being set on the server. */
export const pendingEntry = (role: RoleDef) => `${role.passwordEntry}_PENDING`;

/**
 * Local control DB setup, run inside the Excubitor server process so Vault is
 * written only by its owner. No person enters a password: each is generated with
 * the CSPRNG, stored as a Vault secret before it is used, and handed to initdb /
 * psql only through the secret launcher.
 *
 * @implements SPEC-EX-LOCAL-POSTGRES
 */
export class LocalPostgresSetup {
  private readonly paths: PgLocalPaths;
  private readonly initdb: typeof runInitdb;
  private readonly psql: typeof runPsqlScript;

  constructor(private readonly deps: LocalPostgresDeps) {
    this.paths = deps.paths ?? pgLocalPaths(deps.env);
    this.initdb = deps.initdb ?? runInitdb;
    this.psql = deps.psql ?? runPsqlScript;
  }

  private port(): number {
    const port = this.deps.port();
    if (port === undefined) throw new Error('catalog entry pg-local has no port');
    return port;
  }

  private async requireInstalled(): Promise<void> {
    if (!await exists(join(this.paths.binDir, 'initdb.exe'))) throw new Error('PostgreSQL is not installed; run `npm run local-postgres -- install` first');
  }

  async status(): Promise<LocalPostgresStatus> {
    const names = ROLES.flatMap((role) => [role.passwordEntry, ...(role.url ? [role.url.entry] : [])]);
    const present = new Set(Object.keys(await this.deps.vault().valuesOf(names)));
    return {
      installed: await exists(join(this.paths.binDir, 'initdb.exe')),
      cluster: await hasCluster(this.paths.dataDir).catch(() => null),
      port: this.deps.port() ?? null,
      entries: names.map((name) => ({ name, set: present.has(name) })),
    };
  }

  /**
   * Creates the cluster once and rewrites its settings every time. The superuser
   * password is generated and saved to Vault before initdb runs, so a failure
   * after initdb never leaves a cluster whose password nobody has.
   */
  async initialize(): Promise<{ status: 'initialized' | 'configured' }> {
    await this.requireInstalled();
    const port = this.port();
    const vault = this.deps.vault();
    const { dataDir } = this.paths;
    let status: 'initialized' | 'configured' = 'configured';
    if (!await hasCluster(dataDir)) {
      await assertEmptyOrMissing(dataDir);
      // Reuse a password left by an earlier attempt that failed before initdb finished.
      let password = (await vault.valuesOf([superuser.passwordEntry]))[superuser.passwordEntry];
      if (!password) {
        password = generatePassword();
        await vault.setEntry(superuser.passwordEntry, password);
      }
      await this.initdb({ binDir: this.paths.binDir, dataDir, password, env: this.deps.env, secretDir: this.deps.secretDir });
      status = 'initialized';
    } else if (!(await vault.valuesOf([superuser.passwordEntry]))[superuser.passwordEntry]) {
      throw new Error(`a cluster exists but Vault has no ${superuser.passwordEntry}`);
    }
    await writeClusterConfig(dataDir, port);
    await this.recordRoleList();
    return { status };
  }

  /**
   * Creates roles and databases, generates passwords for roles that have none in
   * Vault (and for `rotate`), and rebuilds the connection URLs and service bindings.
   * Needs the server running on the catalog port.
   *
   * New passwords are written to `<entry>_PENDING` Vault secrets first, set on the
   * server in one transaction, then promoted to the real entries. A crash at any
   * point leaves either the old password in force with the pending one still in
   * Vault, or the new one in force and still in Vault; the next run applies the
   * pending ones again and promotes them, so Vault and the server converge.
   */
  async applyRoles(options: { rotate?: readonly string[] } = {}): Promise<RolesResult> {
    const rotate = new Set(options.rotate ?? []);
    for (const name of rotate) findRole(name);
    const port = this.port();
    const vault = this.deps.vault();
    const current = await vault.valuesOf(ROLES.flatMap((role) => [role.passwordEntry, pendingEntry(role)]));
    const adminPasswords = [current[superuser.passwordEntry], current[pendingEntry(superuser)]].filter((v): v is string => Boolean(v));
    if (adminPasswords.length === 0) throw new Error(`Vault has no ${superuser.passwordEntry}; run initialize first`);
    const run = (script: string, singleTransaction: boolean) => this.asAdmin(adminPasswords, port, script, singleTransaction);

    await run(structureScript(), false);

    const changes = new Map<string, string>();
    const written: RoleDef[] = [];
    for (const role of ROLES) {
      const pending = current[pendingEntry(role)];
      if (pending && !rotate.has(role.name)) {
        changes.set(role.name, pending);
        continue;
      }
      if (rotate.has(role.name) || (!role.superuser && !current[role.passwordEntry])) {
        const password = generatePassword();
        await vault.setEntry(pendingEntry(role), password);
        written.push(role);
        changes.set(role.name, password);
      }
    }
    if (changes.size > 0) {
      try {
        await run(passwordScript(changes), true);
      } catch (error) {
        for (const role of written) {
          const earlier = current[pendingEntry(role)];
          if (earlier) await vault.setEntry(pendingEntry(role), earlier);
          else vault.deleteEntry(pendingEntry(role));
        }
        throw error;
      }
      for (const [name, password] of changes) {
        const role = findRole(name);
        await vault.setEntry(role.passwordEntry, password);
        vault.deleteEntry(pendingEntry(role));
      }
    }

    const restart = await this.writeUrls(vault, port, new Set(changes.keys()));
    await this.recordRoleList();
    return { passwords_set: [...changes.keys()], restart };
  }

  /** Runs a script as the superuser; after an interrupted rotation the pending password is the one in force. */
  private async asAdmin(passwords: string[], port: number, script: string, singleTransaction: boolean): Promise<void> {
    for (const [index, password] of passwords.entries()) {
      try {
        await this.psql({ binDir: this.paths.binDir, port, password, script, singleTransaction, env: this.deps.env, secretDir: this.deps.secretDir });
        return;
      } catch (error) {
        const last = index === passwords.length - 1;
        if (last || !/password authentication failed/.test((error as Error).message)) throw error;
      }
    }
  }

  /** Rebuilds every URL entry from Vault and the catalog port, and binds it to its services. */
  private async writeUrls(vault: Vault, port: number, changed: Set<string>): Promise<string[]> {
    const withUrl = ROLES.filter((role) => role.url);
    const values = await vault.valuesOf(withUrl.flatMap((role) => [role.passwordEntry, role.url!.entry]));
    const restart = new Set<string>();
    for (const role of withUrl) {
      const url = databaseUrl(role.name, values[role.passwordEntry]!, port, role.url!.database);
      if (values[role.url!.entry] !== url) {
        await vault.setEntry(role.url!.entry, url);
        for (const code of role.boundTo ?? []) restart.add(code);
      } else if (changed.has(role.name)) {
        for (const code of role.boundTo ?? []) restart.add(code);
      }
      for (const code of role.boundTo ?? []) bindToService(vault, code, role.url!.entry);
    }
    return [...restart].sort();
  }

  private async recordRoleList(): Promise<void> {
    const vault = this.deps.vault();
    const json = roleListJson();
    const existing = await vault.sharedEntries(ROLE_LIST_ENTRY);
    if (existing.find((entry) => entry.name === ROLE_LIST_ENTRY)?.value !== json) await vault.setSharedEntry(ROLE_LIST_ENTRY, json);
  }
}
