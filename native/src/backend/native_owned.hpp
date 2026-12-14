// What excubitor-backend.exe already does itself, passed to the Node child as EXCUBITOR_NATIVE_OWNS
// (comma separated). Node skips each named part (src/shared/native-owned.ts). Grows stage by stage.
//   retention  the liveness_history sweep (stage 5a-1)
#pragma once

namespace excubitor::backend {

inline constexpr const char* kNativeOwned = "retention";

} // namespace excubitor::backend
