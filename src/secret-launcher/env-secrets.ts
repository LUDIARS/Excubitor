const ENV_NAME = /^[A-Z][A-Z0-9_]*$/;

/**
 * Reads the named secrets from env (Excubitor passes Vault values as env, or the
 * caller hands them in directly). Errors name the missing variables only, never a value.
 */
export function readSecrets(env: NodeJS.ProcessEnv, names: readonly string[]): Record<string, string> {
  if (!Array.isArray(names) || names.length === 0) throw new Error('secretEnv must list at least one variable');
  const secrets: Record<string, string> = {};
  const missing: string[] = [];
  for (const name of names) {
    if (!ENV_NAME.test(name)) throw new Error(`invalid secret env name: ${name}`);
    const value = env[name];
    if (typeof value !== 'string' || value.trim() === '') missing.push(name);
    else secrets[name] = value;
  }
  if (missing.length) throw new Error(`required secret env is not set: ${missing.join(', ')}`);
  return secrets;
}

/**
 * The launched program's environment: everything except the secrets (compared
 * case-insensitively, as Windows does), so they reach it only through the access-limited file.
 */
export function childEnv(env: NodeJS.ProcessEnv, names: readonly string[]): NodeJS.ProcessEnv {
  const strip = new Set(names.map((name) => name.toUpperCase()));
  return Object.fromEntries(Object.entries(env).filter(([key]) => !strip.has(key.toUpperCase())));
}
