import { SWEEP_WINDOW } from './config.js';

/** The latest local time at `minute` (after midnight) that is not after `now`. */
export function latestSlot(now: Date, minute: number): Date {
  const slot = new Date(now.getFullYear(), now.getMonth(), now.getDate(), Math.floor(minute / 60), minute % 60, 0, 0);
  if (slot.getTime() > now.getTime()) slot.setDate(slot.getDate() - 1);
  return slot;
}

/** True from 01:00 to 02:59 local time, while the services' retention sweep runs. */
export function inSweepWindow(now: Date): boolean {
  const minute = now.getHours() * 60 + now.getMinutes();
  return minute >= SWEEP_WINDOW.startMinute && minute < SWEEP_WINDOW.endMinute;
}

/**
 * A backup is due when no run (successful or not) started at or after the latest
 * slot. A night missed while the job was stopped is taken on the next check, but
 * never inside the sweep window (the backup must not hold data the sweep is about to
 * remove). A failed run counts as the night's run: it is not retried every check.
 */
export function backupDue(now: Date, minute: number, lastRunAt: Date | undefined): boolean {
  if (inSweepWindow(now)) return false;
  if (!lastRunAt) return true;
  return lastRunAt.getTime() < latestSlot(now, minute).getTime();
}
