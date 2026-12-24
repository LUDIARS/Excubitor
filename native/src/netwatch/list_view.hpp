// Domain: network-watch
// The list Tela draws over the desktop (src/netwatch/netwatch-list-view.ts, tela-list-format.ts), a text file:
//   TELA_LIST_VIEW 1
//   title\t<heading>
//   status\t<one line>
//   row\t<alert|normal|muted>\t<column>\t...
// UTF-8, LF; tabs and control characters inside a value become spaces; at most 4096 bytes a value and 256 rows.
// Suspicious destinations first, then foreign ones, then the others; what services talk to is left out.
#pragma once

#include "netwatch/capture.hpp"
#include "netwatch/destinations.hpp"

#include <functional>
#include <string>
#include <vector>

namespace excubitor::netwatch {

struct AttributionStatus {
    /** off, running, failed or unsupported */
    std::string state = "off";
    std::optional<std::string> reason;
    std::optional<long long> last_refresh_ms;
    long long attributed = 0;
    long long expired = 0;
    long long pending = 0;
};

struct NetwatchSnapshot {
    CaptureStatus status;
    long long public_observed = 0;
    long long public_without_country = 0;
    /** Unset until the settings of a capture could be read once. */
    std::optional<std::string> home_country;
    /** Newest first. */
    std::vector<AssessedDestination> destinations;
    long long unparsed_lines = 0;
    AttributionStatus attribution;
};

std::string render_list_view(const NetwatchSnapshot& snapshot, std::size_t max_rows, bool include_public,
                             const std::function<std::string(long long ms)>& format_time);

/** toLocaleTimeString('ja-JP', {hour12: false}): "9:05:03", local time. */
std::string local_clock(long long ms);

} // namespace excubitor::netwatch
