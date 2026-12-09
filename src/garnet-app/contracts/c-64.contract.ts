import { FORBIDDEN_OPTIONS, MEMORY_LIMIT, type GarnetArgsInput } from '../server-args.js';

const valueOf = (args: string[], name: string) => {
  const index = args.indexOf(name);
  return index >= 0 ? args[index + 1] : undefined;
};

export default {
  post: (result: string[], input: GarnetArgsInput) =>
    valueOf(result, '--bind') === '127.0.0.1'
    && valueOf(result, '--port') === String(input.port)
    && valueOf(result, '--memory') === MEMORY_LIMIT
    && valueOf(result, '--auth') === 'Acl'
    && valueOf(result, '--acl-file') === input.aclFile
    && FORBIDDEN_OPTIONS.every((option) => !result.includes(option)),
};
