/**
 * 本文の項目が無い POST / DELETE に渡す要求。
 * Excubitor は GET 以外のすべての要求に JSON の content-type を求めるので、送る物が無くても {} を付ける。
 */
export const EMPTY_JSON_BODY = {
  headers: { 'content-type': 'application/json' },
  body: '{}',
} as const satisfies RequestInit;

/** 断られた理由。本文に書いてあれば、それを添える。 */
export async function responseErrorMessage(path: string, res: Response): Promise<string> {
  let message = `${path} ${res.status}`;
  try {
    const body = await res.clone().json() as {
      error?: unknown;
      message?: unknown;
      stderr?: unknown;
      cli?: unknown;
    };
    const detail = typeof body.stderr === 'string' && body.stderr.trim()
      ? body.stderr.trim()
      : typeof body.message === 'string'
        ? body.message
        : typeof body.error === 'string'
          ? body.error
          : chainErrorMessage(body.error);
    if (detail) message += `: ${detail}`;
    if (typeof body.cli === 'string' && body.cli.trim()) message += `\nRun locally: ${body.cli.trim()}`;
  } catch {
    const text = await res.text().catch(() => '');
    if (text) message += `: ${text.slice(0, 200)}`;
  }
  return message;
}

/** チェーンの口の error は { code, message, retryable } の形。 */
function chainErrorMessage(error: unknown): string | null {
  if (typeof error !== 'object' || error === null) return null;
  const { code, message } = error as { code?: unknown; message?: unknown };
  const parts = [code, message].filter((part): part is string => typeof part === 'string' && part !== '');
  return parts.length > 0 ? parts.join(': ') : null;
}
