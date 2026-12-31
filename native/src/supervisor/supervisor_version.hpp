// Domain: local-control
// publishSupervisorVersion (src/local-control/supervisor-version.ts): data/supervisor-version.json
// = {"pid", "started_at", "hash"} (hash: the 12-character HEAD of the Excubitor checkout, or null),
// written to a temporary file (mode 0600) and renamed over the old one. The daily update reads it
// to tell which generation of the supervisor runs which commit.
#pragma once
#include <optional>
#include <string>

namespace excubitor::supervisor {

/** The document text (JSON.stringify of { ...generation, hash }). */
std::string supervisor_version_text(long long pid, const std::string& started_at, const std::optional<std::string>& hash);

/** Writes <root>/data/supervisor-version.json. Throws std::runtime_error. */
void publish_supervisor_version(const std::string& root_dir, long long pid, const std::string& started_at,
                                const std::optional<std::string>& hash);

} // namespace excubitor::supervisor
