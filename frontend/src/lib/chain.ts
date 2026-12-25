import { responseErrorMessage } from './json-request';

/**
 * 時間のかかる操作を、作業チェーンとして頼む (AIFormat protocol/chain-carriage.md)。
 * 1 秒で封筒が返り、終わるまで GET で続きを読む。チェーンを知らない版の本体 (Node 版) は、`ctx` を見ずに、終わってから今までの形で答える。
 */
export interface ChainUnit {
  unit: string;
  name: string;
  key?: string;
  status: string;
  seq: number;
  error?: { kind: string; retryable?: boolean };
}

interface ChainEnvelope {
  seq: number;
  chainState: 'pending' | ChainEnd;
  data?: Record<string, unknown>;
  trace: ChainUnit[];
}

type ChainEnd = 'succeeded' | 'failed' | 'cancelled' | 'timed_out';

export interface ChainResult {
  kind: 'chain';
  state: ChainEnd;
  data?: Record<string, unknown>;
  units: ChainUnit[];
}

export type ChainAnswer<T> = ChainResult | { kind: 'body'; body: T };

/** 根の単位の番号。画面が始めるチェーンは、いつも 1。 */
const ROOT = '1';
/** WebSocket が無いときに、GET の間に置く時間の下限。 */
const READ_INTERVAL_MS = 2_000;
/** 本体の再起動を越えて読み続ける時間。 */
const READ_GIVE_UP_MS = 120_000;

/** UUID v4。crypto.randomUUID は http の LAN の画面では使えない。 */
function newChain(): string {
  const bytes = crypto.getRandomValues(new Uint8Array(16));
  bytes[6] = (bytes[6]! & 0x0f) | 0x40;
  bytes[8] = (bytes[8]! & 0x3f) | 0x80;
  const hex = Array.from(bytes, (byte) => byte.toString(16).padStart(2, '0')).join('');
  return [hex.slice(0, 8), hex.slice(8, 12), hex.slice(12, 16), hex.slice(16, 20), hex.slice(20)].join('-');
}

function isEnvelope(body: unknown): body is ChainEnvelope {
  return typeof body === 'object' && body !== null && 'chainState' in body && 'trace' in body;
}

const pause = (ms: number) => new Promise<void>((done) => { setTimeout(done, ms); });

function post(path: string, body: Record<string, unknown>): Promise<Response> {
  return fetch(path, { method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify(body) });
}

/** 操作を頼み、終わるまで待つ。断られたら例外。 */
export async function postChain<T>(path: string, params: Record<string, unknown>): Promise<ChainAnswer<T>> {
  const result = await runChain<T>(path, params);
  // 本体だけが新しく、監督役が単位で答えられない版のとき。何も始まっていないので、今までの形で頼み直す。
  if (result.kind === 'body' || !result.units.some((unit) => unit.error?.kind === 'supervisor-outdated')) return result;
  const res = await post(path, params);
  if (!res.ok) throw new Error(await responseErrorMessage(path, res));
  return { kind: 'body', body: await res.json() as T };
}

async function runChain<T>(path: string, params: Record<string, unknown>): Promise<ChainAnswer<T>> {
  const chain = newChain();
  const readPath = (afterSeq: number) => `/api/chains/${chain}/${ROOT}?afterSeq=${afterSeq}`;
  let res: Response;
  try {
    res = await post(path, { ctx: { chain, call: ROOT, unitLimit: 256, waitMs: 1_000 }, ...params });
  } catch (error) {
    // 届いたかどうか分からない。古い本体は同じ要求を二度実行するので、送り直さず、受け付けられたかだけを読む。
    const read = await fetch(readPath(0)).catch(() => null);
    // 古い本体は、知らない口に画面の HTML を返す。
    if (!read?.ok || !isEnvelope(await read.clone().json().catch(() => null))) throw error;
    res = read;
  }
  if (!res.ok) throw new Error(await responseErrorMessage(path, res));
  const first: unknown = await res.json();
  if (!isEnvelope(first)) return { kind: 'body', body: first as T };

  const units = new Map<string, ChainUnit>();
  let envelope = first;
  let failingSince: number | null = null;
  for (;;) {
    for (const unit of envelope.trace) units.set(unit.unit, unit);
    if (envelope.chainState !== 'pending') {
      return { kind: 'chain', state: envelope.chainState, data: envelope.data, units: [...units.values()] };
    }
    await pause(READ_INTERVAL_MS);
    const read = await fetch(readPath(envelope.seq)).catch(() => null);
    if (read?.ok) {
      envelope = await read.json() as ChainEnvelope;
      failingSince = null;
      continue;
    }
    failingSince ??= Date.now();
    const gone = read !== null && read.status < 500 && read.status !== 429;
    if (gone || Date.now() - failingSince > READ_GIVE_UP_MS) {
      throw new Error(read === null ? `${path}: 本体に接続できません。操作は続いているかもしれません` : await responseErrorMessage(path, read));
    }
  }
}

const REASONS: Readonly<Record<string, string>> = {
  'service-busy': '同じサービスか、同じ checkout の別の操作が動いています',
  'launch-busy': '別のまとめての操作が動いています',
  'daily-update-active': '毎日の更新が動いています',
  'supervisor-unavailable': '監督役につながりません',
  'supervisor-outdated': '監督役が古い版です',
  'supervisor-failed': '監督役が操作を続けられませんでした',
  'catalog-changed': 'catalog が変わりました',
  interrupted: '途中で途切れました。今の状態を確かめてください',
  'env-missing': '必須の環境変数がありません',
  'vault-unavailable': '環境変数を取り出せません',
  'build-failed': 'ビルドに失敗しました',
  'build-timeout': 'ビルドが時間切れになりました',
  'stop-failed': '止められませんでした',
  'port-in-use': 'port が使われています',
  'launch-credential': '起動の資格を取れません',
  'spawn-failed': 'プロセスを起こせませんでした',
  unhealthy: '起動しましたが、死活確認が通りません',
  exited: '起動してすぐ終わりました',
  'not-ready': '起動の準備が足りません',
  disabled: 'catalog で無効です',
  'excubitor-itself': 'Excubitor 自身は、ここでは操作できません',
};

/** 失敗の理由を、画面に出す言葉で。知らないものはそのまま。 */
export function chainReason(kind: string): string {
  return REASONS[kind] ?? kind;
}

/** 失敗したチェーンの理由。どの単位で止まったかも添える。 */
export function chainFailure(result: ChainResult): string {
  const failed = result.units.find((unit) => unit.unit !== ROOT && unit.error && unit.error.kind !== 'child-failed');
  const unit = failed ?? result.units.find((each) => each.unit === ROOT);
  if (!unit?.error) return result.state === 'timed_out' ? '期限までに終わりませんでした' : result.state;
  return failed ? `${failed.name}: ${chainReason(unit.error.kind)}` : chainReason(unit.error.kind);
}
