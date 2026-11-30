const CREDENTIAL_KEYS = ['client_secret', 'password'] as const;

function parseObject(value: string): Record<string, unknown> | undefined {
  try {
    const parsed: unknown = JSON.parse(value);
    if (parsed !== null && typeof parsed === 'object' && !Array.isArray(parsed)) {
      return parsed as Record<string, unknown>;
    }
  } catch {
    // Diagnostics may contain free text, so this predicate only checks JSON objects.
  }
  return undefined;
}

export default {
  post(result: string, value: string): boolean {
    const original = parseObject(value);
    if (!original) return true;
    return CREDENTIAL_KEYS.every((key) => {
      const field = original[key];
      return typeof field !== 'string' || field.length === 0 || !value.includes(JSON.stringify(key))
        || parseObject(result)?.[key] === '[redacted]';
    });
  },
};
