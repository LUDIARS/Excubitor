/**
 * What excubitor-backend.exe (native) already does itself. The exe passes the list to this Node
 * backend as EXCUBITOR_NATIVE_OWNS (comma separated, native/src/backend/native_owned.hpp) and Node
 * skips each named part, so the two never run the same loop. Without the exe the variable is unset
 * and Node does everything, as before.
 */
export type NativeOwnedPart = 'retention';

export function nativeOwns(part: NativeOwnedPart, env: NodeJS.ProcessEnv = process.env): boolean {
  const raw = env.EXCUBITOR_NATIVE_OWNS;
  if (!raw) return false;
  return raw.split(',').map((item) => item.trim()).includes(part);
}
