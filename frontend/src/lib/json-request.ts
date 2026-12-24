/**
 * 本文の項目が無い POST / DELETE に渡す要求。
 * Excubitor は GET 以外のすべての要求に JSON の content-type を求めるので、送る物が無くても {} を付ける。
 */
export const EMPTY_JSON_BODY = {
  headers: { 'content-type': 'application/json' },
  body: '{}',
} as const satisfies RequestInit;
