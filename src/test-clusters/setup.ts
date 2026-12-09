import type { Vault } from '../vault/vault.js';
import { hashesJson, kvsUrl } from '../garnet-app/acl.js';
import { bindToService } from '../local-postgres/setup.js';
import { databaseUrl, generatePassword } from '../local-postgres/credentials.js';
import { scramVerifier } from '../local-postgres/scram.js';
import { TEST_KVS_USER } from '../garnet-test/users.js';
import { ACCOUNT_LIST_ENTRY, GARNET_TEST_ACCOUNT, PG_TEST_ACCOUNT, TEST_URL_SERVICES, accountListJson, type ClusterCode } from './accounts.js';

export interface TestClustersDeps {
  vault: () => Vault;
  /** Catalog ports (the single source); undefined when the entry is missing. */
  port: (code: ClusterCode) => number | undefined;
}

export interface TestClustersStatus {
  ports: Record<ClusterCode, number | null>;
  /** Vault entry names and whether each is set; never values. */
  entries: { name: string; set: boolean }[];
}

export interface CredentialsResult {
  /** Clusters whose password was generated now. */
  passwords_set: ClusterCode[];
  /** Restart in this order: the test clusters first (they read the verifier / hashes only at start), then the services. */
  restart: string[];
}

/** True when `verifier` was made from `password` (recomputed with its own salt and iterations). */
export function verifierMatches(verifier: string | undefined, password: string): boolean {
  const match = verifier?.match(/^SCRAM-SHA-256\$([0-9]+):([A-Za-z0-9+/=]+)\$/);
  if (!match) return false;
  try {
    return scramVerifier(password, { iterations: Number(match[1]), salt: Buffer.from(match[2]!, 'base64') }) === verifier;
  } catch {
    return false;
  }
}

const ENTRY_NAMES = [PG_TEST_ACCOUNT, GARNET_TEST_ACCOUNT].flatMap((item) => [item.passwordEntry, item.serverEntry, item.urlEntry]);

/**
 * Credentials of the test clusters, run inside the Excubitor server process so Vault is
 * written only by its owner. No person enters a password: each is generated with the
 * CSPRNG and kept as a Vault secret. pg-test gets only the SCRAM verifier and
 * garnet-test only the SHA-256 hash; the URLs go to the services that run DB tests.
 * Every run rebuilds the derived values from the passwords, so a run interrupted
 * halfway is completed by the next one.
 *
 * @implements SPEC-EX-TEST-CLUSTERS
 */
export class TestClustersSetup {
  constructor(private readonly deps: TestClustersDeps) {}

  private port(code: ClusterCode): number {
    const port = this.deps.port(code);
    if (port === undefined) throw new Error(`catalog entry ${code} has no port`);
    return port;
  }

  async status(): Promise<TestClustersStatus> {
    const present = new Set(Object.keys(await this.deps.vault().valuesOf(ENTRY_NAMES)));
    return {
      ports: { 'pg-test': this.deps.port('pg-test') ?? null, 'garnet-test': this.deps.port('garnet-test') ?? null },
      entries: ENTRY_NAMES.map((name) => ({ name, set: present.has(name) })),
    };
  }

  async applyCredentials(options: { rotate?: readonly ClusterCode[] } = {}): Promise<CredentialsResult> {
    const rotate = new Set(options.rotate ?? []);
    const pgPort = this.port('pg-test');
    const kvsPort = this.port('garnet-test');
    const vault = this.deps.vault();
    const current = await vault.valuesOf(ENTRY_NAMES);
    const passwordsSet: ClusterCode[] = [];
    const clusters = new Set<string>();
    const services = new Set<string>();

    const password = async (code: ClusterCode, entry: string): Promise<string> => {
      const existing = current[entry];
      if (existing && !rotate.has(code)) return existing;
      const fresh = generatePassword();
      await vault.setEntry(entry, fresh);
      passwordsSet.push(code);
      return fresh;
    };
    const write = async (entry: string, value: string, restart: () => void) => {
      if (current[entry] !== value) {
        await vault.setEntry(entry, value);
        restart();
      }
    };

    const pgPassword = await password('pg-test', PG_TEST_ACCOUNT.passwordEntry);
    if (!verifierMatches(current[PG_TEST_ACCOUNT.serverEntry], pgPassword)) {
      await vault.setEntry(PG_TEST_ACCOUNT.serverEntry, scramVerifier(pgPassword));
      clusters.add(PG_TEST_ACCOUNT.cluster);
    }
    bindToService(vault, PG_TEST_ACCOUNT.cluster, PG_TEST_ACCOUNT.serverEntry);
    await write(PG_TEST_ACCOUNT.urlEntry, databaseUrl(PG_TEST_ACCOUNT.account, pgPassword, pgPort, PG_TEST_ACCOUNT.database), () => TEST_URL_SERVICES.forEach((code) => services.add(code)));

    const kvsPassword = await password('garnet-test', GARNET_TEST_ACCOUNT.passwordEntry);
    await write(GARNET_TEST_ACCOUNT.serverEntry, hashesJson({ [TEST_KVS_USER.name]: kvsPassword }, [TEST_KVS_USER]), () => clusters.add(GARNET_TEST_ACCOUNT.cluster));
    bindToService(vault, GARNET_TEST_ACCOUNT.cluster, GARNET_TEST_ACCOUNT.serverEntry);
    await write(GARNET_TEST_ACCOUNT.urlEntry, kvsUrl(GARNET_TEST_ACCOUNT.account, kvsPassword, kvsPort), () => TEST_URL_SERVICES.forEach((code) => services.add(code)));

    for (const code of TEST_URL_SERVICES) {
      bindToService(vault, code, PG_TEST_ACCOUNT.urlEntry);
      bindToService(vault, code, GARNET_TEST_ACCOUNT.urlEntry);
    }
    await this.recordAccountList();
    const order: string[] = [PG_TEST_ACCOUNT.cluster, GARNET_TEST_ACCOUNT.cluster];
    return { passwords_set: passwordsSet, restart: [...order.filter((code) => clusters.has(code)), ...[...services].sort()] };
  }

  private async recordAccountList(): Promise<void> {
    const vault = this.deps.vault();
    const json = accountListJson();
    const existing = await vault.sharedEntries(ACCOUNT_LIST_ENTRY);
    if (existing.find((entry) => entry.name === ACCOUNT_LIST_ENTRY)?.value !== json) await vault.setSharedEntry(ACCOUNT_LIST_ENTRY, json);
  }
}
