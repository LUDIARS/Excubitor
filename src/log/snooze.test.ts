import { afterEach, beforeEach, expect, it } from 'vitest';
import { sql } from 'drizzle-orm';
import { db, resetDbClientForTests } from '../db/client.js';
import { closeDb, openDb } from '../db/index.js';
import { wakeSnoozedTasks } from './snooze.js';

beforeEach(() => {
  closeDb();
  resetDbClientForTests();
  openDb(':memory:');
});
afterEach(() => {
  closeDb();
  resetDbClientForTests();
});

it('opens again what was put off until now, and nothing else', () => {
  for (const [id, state, until] of [['due', 'snoozed', 10], ['later', 'snoozed', 11], ['always', 'snoozed', null], ['done', 'resolved', 1]] as const) {
    db().run(sql`
      INSERT INTO error_tasks (id, severity, summary, state, snooze_until, first_seen_at, last_seen_at)
      VALUES (${id}, 'error', 'x', ${state}, ${until}, 1, 1)
    `);
  }
  expect(wakeSnoozedTasks(10)).toBe(1);
  expect(db().all(sql`SELECT id FROM error_tasks WHERE state = 'open'`)).toEqual([{ id: 'due' }]);
});
