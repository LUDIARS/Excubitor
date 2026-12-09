import type { RestoreRecord } from '../records.js';

export default {
  post: (result: string[], record: RestoreRecord) =>
    (result.length === 0) === (record.state === 'restored' && record.countsMatched && record.steps.every((step) => Boolean(step.doneAt))),
};
