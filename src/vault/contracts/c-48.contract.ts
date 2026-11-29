export default {
  post: (result: boolean, entry: { secret?: boolean }) => result === (entry.secret !== false),
};
