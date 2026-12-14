// What excubitor-backend.exe already does itself, passed to the Node child as EXCUBITOR_NATIVE_OWNS
// (comma separated). Node skips each named part (src/shared/native-owned.ts). Grows stage by stage.
//   retention      the liveness_history sweep (stage 5a-1)
//   catalog-watch  the catalog file watch; the exe asks Node to reload (stage 5a-2)
#pragma once

namespace excubitor::backend {

inline constexpr const char* kNativeOwned = "retention,catalog-watch";

/** Paths the exe calls on the Node child's internal port; 17332 never relays them. */
inline constexpr const char* kNativeInternalPrefix = "/api/v1/internal/native/";

} // namespace excubitor::backend
