// Domain: http-api
#include "backend/host_collector.hpp"
#include "db/sqlite.hpp"
#include <lapilli/fs.hpp>
#include <algorithm>
#include <filesystem>
#include <cmath>
#include <limits>

namespace excubitor::backend {
namespace {
using memory::Millis;
using lapilli::Json;
constexpr auto maximum = std::numeric_limits<Millis>::max();

Millis duration(double value) {
    if (!(value > 0 && value < static_cast<double>(maximum)))
        throw std::invalid_argument("invalid host monitoring duration");
    return static_cast<Millis>(std::ceil(value));
}

bool already_stored(db::Database& db, Millis at) {
    return !db.all("SELECT 1 FROM memory_samples WHERE target_kind='host' AND target_key='host' "
                   "AND source='host' AND sampled_at>=? LIMIT 1",{at}).empty();
}

template<class T> Json nullable(std::optional<T> value) {
    return value ? Json(*value) : Json(nullptr);
}
} // namespace

namespace {
void check_fixture(db::Database& db) {
    db.exec("PRAGMA busy_timeout=350; PRAGMA trusted_schema=OFF");
    if (db::as_integer(db.all("PRAGMA application_id").at(0).at(0)) != 0x45584631)
        throw std::runtime_error("unmarked fixture");
}
} // namespace

HostCollector::HostCollector(const std::string& root, Store store) : lease_(root), store_(store),
    path_(lapilli::fs::to_utf8(lapilli::fs::from_utf8(root) / "data" /
        (store==Store::fixture ? "observation-fixture.sqlite" : "excubitor.sqlite"))) {
    if (store_==Store::fixture) {
        const auto file = lapilli::fs::from_utf8(path_);
        if (!std::filesystem::is_regular_file(std::filesystem::symlink_status(file)) ||
            std::filesystem::hard_link_count(file)!=1 || std::filesystem::is_symlink(file.parent_path()))
            throw std::runtime_error("invalid fixture path");
        db::Database db(path_,db::Database::Mode::read_only);
        check_fixture(db);
    }
}

void HostCollector::stop() {
    std::lock_guard lock(mutex_);
    stopped_ = true;
}

HostCollector::Result HostCollector::poll(const Json& monitor, const Clock& clock, const Source& sample,
                                          const ProcessBatch* processes) {
    std::unique_lock lock(mutex_,std::try_to_lock);
    if (!lock || stopped_) return Result::skipped;
    const auto start = clock();
    if (start < next_) return Result::skipped;
    const auto interval = std::max<Millis>(10000,duration(monitor.at("interval_sec").get<double>() * 1000));
    const auto keep = duration(monitor.at("retention_hours").get<double>() * 3600000);
    auto collect = [&]() -> Result {
        if (!monitor.at("enabled").get<bool>()) return Result::skipped;
        db::Database db(path_,db::Database::Mode::existing);
        if (store_==Store::fixture) check_fixture(db);
        db.exec("PRAGMA trusted_schema=OFF");
        if (already_stored(db,start)) return Result::skipped;
        const auto data = sample(200);
        const auto at = clock();
        if (at < start) return Result::failed;
        auto used = memory::host_used(data.total,data.free);
        if (used && *used > static_cast<memory::Bytes>(maximum)) return Result::failed;
        const auto cpu = data.before && data.after ? memory::host_cpu(*data.before,*data.after) : std::nullopt;
        Json detail{{"totalMemBytes",nullable(data.total)},{"freeMemBytes",nullable(data.free)},
                    {"cpuCount",nullable(data.cores)}};
        // No write lock during sampling. Closing this connection rolls back any
        // incomplete transaction, including a failed retention sweep.
        db.exec("BEGIN IMMEDIATE");
        if (store_==Store::fixture) check_fixture(db);
        if (already_stored(db,at)) return Result::skipped;
        db.run("INSERT INTO memory_samples(target_kind,target_key,source,sampled_at,rss_bytes,cpu_pct,detail) "
               "VALUES('host','host','host',?,?,?,?)",
               {at,used ? db::Value(static_cast<Millis>(*used)) : db::Value{},
                cpu ? db::Value(*cpu) : db::Value{},lapilli::json::stringify(detail)});
        db.run("DELETE FROM memory_samples WHERE target_kind='host' AND target_key='host' "
               "AND source='host' AND sampled_at<?",{at-keep});
        auto pending = marks_;
        if (processes) store_process_samples(db,*processes,start,at,keep,data.cores.value_or(0),pending);
        db.exec("COMMIT");
        marks_.swap(pending);
        return Result::stored;
    };
    auto result = Result::failed;
    try { result = collect(); }
    catch (const std::exception&) { /* Retry only at the next scheduled time. */ }
    const auto end = std::max(start,clock());
    next_ = std::min(end,maximum-interval) + interval;
    return result;
}
} // namespace excubitor::backend
