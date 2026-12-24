// Domain: viewer
// Which services the combined viewer shows and where they are (src/viewer/catalog.ts, urls.ts): every service under
// /viewer/apps/<code>/ of one origin, its own references led back there.
#pragma once

#include <lapilli/json.hpp>
#include <lapilli/url.hpp>

#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace excubitor::viewer {

using lapilli::Json;

struct Entry {
    std::string code;
    std::string name;
    std::string href;
    /** Why it is not shown; unset for the ones that are. */
    std::optional<std::string> excluded;
};

struct Target {
    std::string code;
    /** "/viewer/apps/<code>" */
    std::string prefix;
    lapilli::url::Url upstream;
    /** "http://localhost:5173" -> the prefix of the service there, in order. */
    std::vector<std::pair<std::string, std::string>> origins;
};

/** Letters, digits, '_' and '-', not beginning with one of the last two. */
bool is_code(const std::string& code);

/** viewerEntries and viewerTarget; `corpus` is service_prefs.uses_corpus. */
std::vector<Entry> viewer_entries(const Json& catalog, const std::map<std::string, bool>& corpus);
std::optional<Target> viewer_target(const Json& catalog, const std::map<std::string, bool>& corpus, const std::string& code);

/** viewerUrl: a reference in the service's page as one of the viewer; others stay as they are. */
std::string viewer_url(const std::string& value, const Target& target);

/** upstreamRequestUrl: path and query at the service for a request of the viewer ("/viewer/apps/x/a?b"); null when it is not one of the target. */
std::optional<std::string> upstream_path(const std::string& request_target, const Target& target);

} // namespace excubitor::viewer
