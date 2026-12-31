import { execFileSync } from 'node:child_process';
import { mkdtempSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest';
import { sql } from 'drizzle-orm';
import type { Service } from '../catalog/loader.js';
import { db, resetDbClientForTests } from '../db/client.js';
import { closeDb, openDb } from '../db/index.js';

vi.mock('../shared/logger.js', () => ({
  createNamedLogger: () => ({ info: vi.fn(), warn: vi.fn(), error: vi.fn() }),
}));

import { CheckoutDirtyError, endInterruptedRuns, runAutoFix } from './runner.js';

describe('auto-fix runs and the checkout they work in', () => {
  let checkout: string;

  beforeEach(() => {
    closeDb();
    resetDbClientForTests();
    openDb(':memory:');
    db().run(sql`INSERT INTO services (id, code, name, catalog_snapshot) VALUES ('s', 'web', 'Web', '{}')`);
    db().run(sql`INSERT INTO service_instances (id, service_id, state) VALUES ('si', 's', 'running')`);
    db().run(sql`
      INSERT INTO error_tasks (id, service_instance_id, severity, summary, first_seen_at, last_seen_at)
      VALUES ('t1', 'si', 'error', 'it broke', 1, 1)
    `);
    checkout = mkdtempSync(join(tmpdir(), 'excubitor-auto-fix-'));
    execFileSync('git', ['init', '-q'], { cwd: checkout });
    execFileSync('git', ['-c', 'user.name=t', '-c', 'user.email=t@example.invalid', '-c', 'commit.gpgsign=false', 'commit', '-q', '--allow-empty', '-m', 'first'], { cwd: checkout });
  });

  afterEach(() => {
    closeDb();
    resetDbClientForTests();
    rmSync(checkout, { recursive: true, force: true });
  });

  it('refuses a checkout with uncommitted changes before anything runs, every time', async () => {
    writeFileSync(join(checkout, 'mine.txt'), 'work in progress');
    const service = { code: 'web', name: 'Web', cwd: checkout, auto_fix: { enabled: true, branch_prefix: 'fix/' } } as unknown as Service;
    const run = () => runAutoFix({ errorTaskId: 't1', service, triggeredBy: 'manual', summary: 'it broke', logExcerpt: '' });
    await expect(run()).rejects.toBeInstanceOf(CheckoutDirtyError);
    await expect(run()).rejects.toBeInstanceOf(CheckoutDirtyError);
    expect(db().all(sql`SELECT id FROM auto_fix_runs`)).toEqual([]);
    expect(execFileSync('git', ['status', '--porcelain'], { cwd: checkout }).toString()).toBe('?? mine.txt\n');
  });

  it('ends what an earlier process left under way and leaves the rest', () => {
    for (const state of ['running', 'fixed', 'verifying', 'succeeded']) {
      db().run(sql`
        INSERT INTO auto_fix_runs (id, error_task_id, service_code, agent, state, action_type, triggered_by, started_at)
        VALUES (${state}, 't1', 'web', 'claude-code', ${state}, 'fix', 'manual', 1)
      `);
    }
    db().run(sql`UPDATE error_tasks SET auto_fix_state = 'running', auto_fix_run_id = 'verifying' WHERE id = 't1'`);
    expect(endInterruptedRuns()).toBe(3);
    expect(db().all(sql`SELECT id FROM auto_fix_runs WHERE state = 'succeeded'`)).toEqual([{ id: 'succeeded' }]);
    expect(db().all(sql`SELECT auto_fix_state FROM error_tasks`)).toEqual([{ auto_fix_state: 'failed' }]);
    expect(endInterruptedRuns()).toBe(0);
  });
});
