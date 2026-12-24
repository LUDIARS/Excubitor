// Domain: update
// The files between Ergo's `ergo_pkg watch` and this side (src/update/ergo-watch/{types,reports,delivery-state}.ts):
// events.json of a run, a host's .ergo/watch-report.json, and what this side still owes its readers.
#pragma once

#include <lapilli/json.hpp>

#include <string>
#include <vector>

namespace excubitor::ergo_watch {

using lapilli::Json;

/** A checkout that is watched, and the services that live in it. */
struct WatchHost {
    std::string dir;
    std::vector<std::string> service_codes;
    bool is_private = false;
};

/** {schema, generated_at, hosts, events, sources}. Throws when it is not one. */
Json parse_events(const Json& document);
Json read_events_file(const std::string& out_dir);
/** Events of a run before are never told again after one that failed. */
void clear_events_file(const std::string& out_dir);

/** {schema, host, generated_at, pending, sources}; null when it is missing or broken. */
Json read_host_report(const std::string& dir);

struct HostReport {
    WatchHost host;
    Json report;
};

/** {schema, last_summary_date, since_summary, outbox, concordia_outbox}; a broken one starts over. */
Json read_delivery_state(const std::string& state_dir);
void write_delivery_state(const std::string& state_dir, const Json& state);

/** The local date, YYYY-MM-DD. */
std::string local_date(long long now_ms);
/** Once a day, from `summary_hour` o'clock on. */
bool is_summary_due(const Json& state, long long now_ms, int summary_hour);

} // namespace excubitor::ergo_watch
