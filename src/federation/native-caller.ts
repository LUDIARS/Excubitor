/**
 * 拠点間リスナーを持つ excubitor-backend.exe が確かめ終えた相手 (段5g)。
 *
 * exe は署名・Cr の確認・再送の拒否まで済ませてから、 まだ Node が答える受け口 (依頼、 git bundle、
 * revisor-build、 Colab) へ要求を回す。 そのとき相手の情報を `x-excubitor-native-caller` (base64url の JSON) に
 * 入れ、 この起動だけの token を添える。 exe は外から来た `x-excubitor-native-*` を必ず落とすので、 この組は
 * exe からしか届かない。
 *
 * @implements SPEC-SECURITY-MESH-CR-AUTH
 */

import { z } from 'zod';
import { nativeOwns, nativeTokenMatches } from '../shared/native-owned.js';
import type { FederationCaller } from './peer-auth.js';

export const NATIVE_CALLER_HEADER = 'x-excubitor-native-caller';

const CallerSchema = z.object({
  peerId: z.string().min(1),
  peerName: z.string(),
  claimedNode: z.null(),
  authMode: z.enum(['legacy-monitor', 'cr-v1']),
  subject: z.string().optional(),
  audience: z.string().optional(),
  expiresAt: z.number().optional(),
  grants: z.array(z.object({ action: z.string(), resource: z.string(), keys: z.array(z.string()).optional() })).optional(),
});

/** exe が確かめた相手。 exe から来た要求でなければ null。 */
export function nativeCaller(
  header: (name: string) => string | undefined,
  env: NodeJS.ProcessEnv = process.env,
): FederationCaller | null {
  const encoded = header(NATIVE_CALLER_HEADER);
  if (!encoded || !nativeOwns('federation', env) || !nativeTokenMatches(header('x-excubitor-native-token'), env)) return null;
  const parsed = CallerSchema.safeParse(JSON.parse(Buffer.from(encoded, 'base64url').toString('utf8')));
  return parsed.success ? parsed.data as FederationCaller : null;
}
