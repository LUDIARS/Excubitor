import { sql } from 'drizzle-orm';
import { db } from '../db/client.js';
import { createNamedLogger } from '../shared/logger.js';

const logger = createNamedLogger('excubitor.error-detector');

/** Error tasks put off until a time that has come are open again. Returns how many. */
export function wakeSnoozedTasks(now = Date.now()): number {
  return db().run(sql`
    UPDATE error_tasks SET state = 'open', updated_at = ${now} WHERE state = 'snoozed' AND snooze_until <= ${now}
  `).changes;
}

/** Looks once a minute. The C++ backend does the same (log/error_detector). */
export function startSnoozeLoop(intervalMs = 60_000): { stop: () => void } {
  const timer = setInterval(() => {
    try {
      wakeSnoozedTasks();
    } catch (error) {
      logger.warn({ err: error instanceof Error ? error.message : String(error) }, 'snoozed error tasks could not be opened again');
    }
  }, intervalMs);
  timer.unref();
  return { stop: () => clearInterval(timer) };
}
