// Domain: viewer
// data/viewer-manifest.json (src/viewer/manifest.ts, monitor-snapshot.ts, publish-manifest.ts, read-directory.ts): the management
// process writes what the viewer worker may show and where it is; the worker reads nothing else of Excubitor. It is good for 30
// seconds and written again every 10: when the management process is gone, the viewer closes by itself.
#pragma once

#include "viewer/target.hpp"

namespace excubitor::viewer {

struct Manifest {
    std::vector<Entry> entries;
    std::vector<Target> targets;
    /** {"projects":[...]} or null */
    Json monitor;

    [[nodiscard]] const Target* target(const std::string& code) const;
};

/** Checks every part; throws when it is broken or no longer good. */
Manifest parse_manifest(const std::string& text, long long now_ms);
/** The file, at most 1 MiB. Throws. */
Manifest read_manifest(const std::string& file, long long now_ms);

/** monitorSnapshotSchema: the few fields of the project cards the viewer may show. Throws when one of them is missing. */
Json monitor_snapshot(const Json& projects);

/** `monitor`: {"projects":[...]} or null. */
void publish_manifest(const std::string& file, const Json& catalog, const std::map<std::string, bool>& corpus, const Json& monitor, long long now_ms);

/** viewerServiceEntries: the entries with "up", "down" or "unknown". */
Json service_entries(const Manifest& manifest);

} // namespace excubitor::viewer
