import { USER_PERMISSIONS } from '../users.js';

export default {
  post: (result: string, hashes: Record<string, string>) => {
    const lines = result.trim().split('\n');
    return lines[0] === 'user default off'
      && lines.slice(1).every((line) => /^user [a-z_]+ on #[0-9a-f]{64} /.test(line) && line.endsWith(USER_PERMISSIONS))
      && !/(^|\s)[>]/.test(result)
      && Object.values(hashes).every((hash) => result.includes(`#${hash} `));
  },
};
