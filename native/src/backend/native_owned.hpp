// Domain: http-api
// What excubitor-backend.exe already does itself, passed to the Node child as EXCUBITOR_NATIVE_OWNS
// (comma separated). Node skips each named part (src/shared/native-owned.ts). Grows stage by stage.
//   retention      the liveness_history sweep (stage 5a-1)
//   catalog-watch  the catalog file watch; the exe asks Node to reload (stage 5a-2)
//   monitor        the process list, the health and inventory rounds and their Discord messages
//                  (stage 5b); the exe hands Node the process list and the health results
//   updates        the update state of every checkout and the scan for new repositories (stage 5c): the exe
//                  answers their routes, so Node neither mounts them nor runs git for them
//   logs           the log tails, the error rules, the daily Parquet packing and the log routes (stage 5d)
//   memory         the memory and CPU samples, their error tasks and this machine's alerts (stage 5e); the exe
//                  hands Node the alerts
//   federation     the other nodes (stage 5g): who they are, their health, the overview, the listener for them, and the
//                  operations, bundles and builds they and this node ask for.
//   guards         what guards this machine (stage 5h): the traffic watch, the blocks, the DNS filter, the Cloudflare
//                  broker, the public entrance with its record and daily report, the security reports
//   viewer         data/viewer-manifest.json, what the viewer worker may show (stage 5i)
//   mcp            /mcp and this backend's entry in <arsRoot>/.mcp.json (stage 6a)
//   auto-fix       the crashes of Anatomia handed to Concordia (stage 6c); the runs of Claude Code start only from routes
//   aws-compute    the computing jobs on AWS, their loop and their routes (stage 6d)
//   colab          the Colab job of this site and its routes, here and for the head office (stage 6e)
//   pg-backup      the hourly prune of pg-local's backups (stage 6f)
#pragma once

namespace excubitor::backend {

inline constexpr const char* kNativeOwned = "retention,catalog-watch,monitor,updates,logs,memory,federation,guards,viewer,mcp,auto-fix,aws-compute,colab,pg-backup";

/** Paths the exe calls on the Node child's internal port; 17332 never relays them. */
inline constexpr const char* kNativeInternalPrefix = "/api/v1/internal/native/";

} // namespace excubitor::backend
