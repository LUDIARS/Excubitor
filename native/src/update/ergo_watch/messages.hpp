// Domain: update
// What Ergo's package news reads like in Discord (src/update/ergo-watch/{event-format,summary-format,labels}.ts).
// Everything that came from outside passes redact_value; titles and branch names are never shown.
#pragma once

#include <lapilli/json.hpp>

#include <string>
#include <vector>

namespace excubitor::ergo_watch {

using lapilli::Json;

/** formatEventMessage: one event, in as many messages as it needs. */
std::vector<std::string> format_event_message(const Json& event);

/** formatDailySummary: `reports` are the hosts' own; `sources` null when unknown. */
std::vector<std::string> format_daily_summary(const std::string& date, long long new_events, std::vector<Json> reports, const Json& sources);

/** What the command prints. */
std::string format_run_text(std::size_t event_count, const std::vector<std::string>& messages);

/** A rev as seven hex digits; "" when it is none. */
std::string sha7(const std::string& rev);
/** In a code span, redacted; "—" for nothing. */
std::string code_span(const std::string& value);

} // namespace excubitor::ergo_watch
