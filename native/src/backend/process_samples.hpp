// Domain: http-api
#pragma once
#include "db/sqlite.hpp"
#include "memory/observation.hpp"
#include <lapilli/json.hpp>
#include <string>

namespace excubitor::backend {
struct ProcessBatch {
    const lapilli::Json& services; // validated catalog services
    memory::Millis sampled_at;
    const std::vector<memory::Process>& rows;
};

struct CpuMark {
    std::string instance;
    std::int64_t pid;
    memory::Millis at;
    double cpu_ms;
};
using CpuMarks = std::map<std::string,CpuMark>;

// The caller owns the host tick's transaction and publishes marks only after commit.
void store_process_samples(db::Database& db, const ProcessBatch& batch, memory::Millis start,
                           memory::Millis at, memory::Millis keep, unsigned cores, CpuMarks& marks);
} // namespace excubitor::backend
