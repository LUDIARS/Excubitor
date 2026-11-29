import { createHash } from 'node:crypto';

export default {
  post(result: boolean, file: { size: number; sha256: string }, bytes: Buffer): boolean {
    return result === (file.size === bytes.length && file.sha256 === createHash('sha256').update(bytes).digest('hex'));
  },
};
