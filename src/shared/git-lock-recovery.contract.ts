import type { ExecResult } from './exec.js';

export default {
  post: (result: ExecResult, _command: string, _args: string[], _cwd: string, failure: ExecResult) =>
    result === failure || (
      !result.ok &&
      result.stdout === failure.stdout &&
      result.stderr.startsWith(failure.stderr) &&
      (result.code === 3
        ? result.stderr.includes('Structor refused')
        : result.stderr.includes('Structor unavailable') ||
          result.stderr.includes('Structor lock recovery failed') ||
          (result.code === failure.code && result.stderr.includes('Git command was not retried')))
    ),
};
