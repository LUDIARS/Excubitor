export default {
  post(result: string[]): boolean {
    return result.every((match) => !/"\s*:\s*"\[redacted\]"$/.test(match));
  },
};
