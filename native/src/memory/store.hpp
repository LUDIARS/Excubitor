// Domain: resource-monitoring
// memory_samples and what is found in it (src/memory/store.ts).
#pragma once

#include "db/shared_database.hpp"
#include "memory/rules.hpp"

#include <lapilli/json.hpp>

#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace excubitor::memory {

struct Sample {
    /** service, wsl or host */
    std::string kind;
    /** The service code, the distribution, "vmmem" or "host". */
    std::string key;
    std::optional<std::string> instance_id;
    /** process, docker, metrics, wsl or host */
    std::string source;
    std::optional<double> rss_bytes;
    std::optional<double> heap_used_bytes;
    std::optional<double> heap_total_bytes;
    std::optional<double> external_bytes;
    std::optional<double> array_buffers_bytes;
    std::optional<double> cpu_pct;
    std::optional<long long> pid;
    /** null: none */
    lapilli::Json detail;
};

/** insertSamples: all at one moment, in one transaction. */
void insert_samples(db::SharedDatabase& database, const std::vector<Sample>& samples, long long now_ms);
/** pruneSamples */
void prune_samples(db::SharedDatabase& database, long long before_ms);

struct SeriesQuery {
    std::string kind;
    std::string key;
    double since_ms = 0;
    std::optional<std::string> source;
    std::optional<std::string> instance_id;
};
/** querySeries: {t, rss, heap_used, heap_total, external, array_buffers, cpu} by time. */
lapilli::Json query_series(db::SharedDatabase& database, const SeriesQuery& query);
/** One column of a series, without its nulls: "rss" or "cpu". */
std::vector<Point> points_of(const lapilli::Json& series, const char* column);

/** latestPerTarget: the newest row of each kind, key and source, with `service_started_at`. */
lapilli::Json latest_samples(db::SharedDatabase& database);
/** The WSL targets with a sample since then. */
std::vector<std::string> wsl_targets(db::SharedDatabase& database, long long since_ms);

struct RunningInstance {
    std::string instance_id;
    std::optional<long long> pid;
    std::optional<long long> started_at;
};
/** loadRunningInstances: by service code. */
std::map<std::string, RunningInstance> running_instances(db::SharedDatabase& database);

/**
 * raiseLeakTask: one open error task for each `prefix` and instance; a repeat counts it up. True when it
 * was made.
 */
bool raise_task(db::SharedDatabase& database, const std::optional<std::string>& instance_id, const std::string& prefix, const std::string& summary,
                const std::string& new_id);

} // namespace excubitor::memory
