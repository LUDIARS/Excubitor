/**
 * Excubitor entry for catalog code pg-backup. The catalog has no timed start, so this
 * stays running and checks every few minutes: it removes generations past their age
 * and takes the night's backup once the scheduled time has passed (after the
 * services' retention sweep). It refuses to start, exiting non-zero, when the
 * generation days exceed the shortest retention of the data in the backup, or when
 * the key or the backup_reader URL from Vault is missing.
 *
 * @implements SPEC-EX-PG-BACKUP
 */
import { createBackupJob, jobSettings } from './job.js';
import { pgBackupPaths } from './paths.js';

const CHECK_INTERVAL_MS = 5 * 60 * 1000;

async function main(): Promise<void> {
  const settings = jobSettings(process.env);
  const job = await createBackupJob({ settings, paths: pgBackupPaths() });
  console.log(`[pg-backup] waiting; generations are kept ${settings.retentionDays} days (key ${settings.keyId})`);
  for (;;) {
    await job.tick();
    await new Promise((resolve) => setTimeout(resolve, CHECK_INTERVAL_MS));
  }
}

main().catch((error: unknown) => {
  console.error(`[pg-backup] ${error instanceof Error ? error.message : String(error)}`);
  process.exit(1);
});
