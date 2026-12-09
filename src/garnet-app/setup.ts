import type { Vault } from '../vault/vault.js';
import { bindToService } from '../local-postgres/setup.js';
import { generatePassword } from '../local-postgres/credentials.js';
import { hashesJson, kvsUrl } from './acl.js';
import { isArchiveInstalled } from './install.js';
import { GARNET_APP_CODE, garnetAppPaths, type GarnetAppPaths } from './paths.js';
import { DOTNET_RUNTIME_RELEASE, GARNET_RELEASE } from './release.js';
import { HASHES_ENTRY, KVS_USERS, USER_LIST_ENTRY, findUser, userListJson } from './users.js';

export interface GarnetAppDeps {
  vault: () => Vault;
  /** Port of catalog entry garnet-app (the single source); undefined when the entry is missing. */
  port: () => number | undefined;
  paths?: GarnetAppPaths;
  env?: NodeJS.ProcessEnv;
}

export interface GarnetAppStatus {
  installed: boolean;
  port: number | null;
  /** Vault entry names and whether each is set; never values. */
  entries: { name: string; set: boolean }[];
}

export interface UsersResult {
  /** Users whose password was generated now. */
  passwords_set: string[];
  /** Services to restart, garnet-app first (it reads the ACL only when it starts). */
  restart: string[];
}

/**
 * App KVS setup, run inside the Excubitor server process so Vault is written only by
 * its owner. No person enters a password: each is generated with the CSPRNG and
 * stored as a Vault secret. garnet-app gets only the SHA-256 hashes; each service
 * gets its own URL.
 *
 * Garnet keeps no state on disk, so there is no server-side step: every run rebuilds
 * the hashes and URLs from the password entries, and a run interrupted halfway is
 * completed by the next one.
 *
 * @implements SPEC-EX-GARNET-APP
 */
export class GarnetAppSetup {
  private readonly paths: GarnetAppPaths;

  constructor(private readonly deps: GarnetAppDeps) {
    this.paths = deps.paths ?? garnetAppPaths(deps.env);
  }

  private entryNames(): string[] {
    return [HASHES_ENTRY, ...KVS_USERS.flatMap((user) => [user.passwordEntry, user.urlEntry])];
  }

  async status(): Promise<GarnetAppStatus> {
    const names = this.entryNames();
    const present = new Set(Object.keys(await this.deps.vault().valuesOf(names)));
    return {
      installed: await isArchiveInstalled(this.paths.runtimeDir, DOTNET_RUNTIME_RELEASE) && await isArchiveInstalled(this.paths.garnetDir, GARNET_RELEASE),
      port: this.deps.port() ?? null,
      entries: names.map((name) => ({ name, set: present.has(name) })),
    };
  }

  /**
   * Generates passwords for users that have none (and for `rotate`), then rebuilds
   * the hash entry bound to garnet-app and each service's URL entry.
   */
  async applyUsers(options: { rotate?: readonly string[] } = {}): Promise<UsersResult> {
    const rotate = new Set(options.rotate ?? []);
    for (const name of rotate) findUser(name);
    const port = this.deps.port();
    if (port === undefined) throw new Error(`catalog entry ${GARNET_APP_CODE} has no port`);
    const vault = this.deps.vault();
    const current = await vault.valuesOf(this.entryNames());

    const passwords: Record<string, string> = {};
    const generated: string[] = [];
    for (const user of KVS_USERS) {
      let password = current[user.passwordEntry];
      if (!password || rotate.has(user.name)) {
        password = generatePassword();
        await vault.setEntry(user.passwordEntry, password);
        generated.push(user.name);
      }
      passwords[user.name] = password;
    }

    const restart: string[] = [];
    const hashes = hashesJson(passwords);
    if (current[HASHES_ENTRY] !== hashes) {
      await vault.setEntry(HASHES_ENTRY, hashes);
      restart.push(GARNET_APP_CODE);
    }
    bindToService(vault, GARNET_APP_CODE, HASHES_ENTRY);

    const services = new Set<string>();
    for (const user of KVS_USERS) {
      const url = kvsUrl(user.name, passwords[user.name]!, port);
      if (current[user.urlEntry] !== url) {
        await vault.setEntry(user.urlEntry, url);
        for (const code of user.boundTo) services.add(code);
      }
      for (const code of user.boundTo) bindToService(vault, code, user.urlEntry);
    }
    await this.recordUserList();
    return { passwords_set: generated, restart: [...restart, ...[...services].sort()] };
  }

  private async recordUserList(): Promise<void> {
    const vault = this.deps.vault();
    const json = userListJson();
    const existing = await vault.sharedEntries(USER_LIST_ENTRY);
    if (existing.find((entry) => entry.name === USER_LIST_ENTRY)?.value !== json) await vault.setSharedEntry(USER_LIST_ENTRY, json);
  }
}
