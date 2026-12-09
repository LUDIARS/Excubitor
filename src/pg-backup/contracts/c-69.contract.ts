import type { RetentionCheck } from '../policy.js';

export default {
  post: (result: RetentionCheck, generationDays: number) =>
    result.generationDays === generationDays
    && result.ok === (result.violations.length === 0)
    && result.ok === (result.shortest.days >= generationDays)
    && result.violations.every((item) => item.days < generationDays),
};
