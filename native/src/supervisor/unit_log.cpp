// Domain: local-control
#include "supervisor/unit_log.hpp"

#include "common/json_fields.hpp"

#include <algorithm>
#include <utility>

namespace excubitor::supervisor {
namespace {

Json error_json(const UnitFailure& failure) { return Json{{"kind", failure.kind}, {"retryable", failure.retryable}}; }

} // namespace

Json ServiceUnit::json() const {
    Json out = Json::object();
    out["name"] = name;
    out["status"] = status;
    if (started_at) out["started_at"] = *started_at;
    if (finished_at) out["finished_at"] = *finished_at;
    if (effect) out["effect"] = *effect;
    if (result) out["result"] = *result;
    if (error) out["error"] = error_json(*error);
    return out;
}

UnitLog::UnitLog(std::function<long long()> now_ms, std::function<void()> changed) : now_ms_(std::move(now_ms)), changed_(std::move(changed)) {}

ServiceUnit* UnitLog::find(const std::string& name) {
    const auto found = std::ranges::find(units_, name, &ServiceUnit::name);
    return found == units_.end() || found->finished_at ? nullptr : &*found;
}

void UnitLog::change(const std::function<bool()>& write) {
    {
        std::lock_guard lock(mutex_);
        ++seq_;
        if (!write()) return;
    }
    wake_.notify_all();
    if (changed_) changed_();
}

void UnitLog::plan(const std::vector<std::string>& names) {
    change([&] {
        for (const auto& name : names) {
            ServiceUnit unit;
            unit.name = name;
            unit.seq = seq_;
            units_.push_back(std::move(unit));
        }
        return !names.empty();
    });
}

void UnitLog::start(const std::string& name) {
    change([&] {
        auto* unit = find(name);
        if (!unit) return false;
        unit->status = "running";
        unit->started_at = now_ms_();
        unit->seq = seq_;
        return true;
    });
}

void UnitLog::succeed(const std::string& name, std::optional<Json> result, const std::string& effect) {
    change([&] {
        auto* unit = find(name);
        if (!unit) return false;
        unit->status = "succeeded";
        unit->finished_at = now_ms_();
        unit->effect = effect;
        unit->result = std::move(result);
        unit->seq = seq_;
        return true;
    });
}

void UnitLog::fail(const std::string& name, UnitFailure failure) {
    change([&] {
        auto* unit = find(name);
        if (!unit) return false;
        const auto at = now_ms_();
        unit->status = "failed";
        unit->finished_at = at;
        unit->effect = failure.effect;
        unit->error = std::move(failure);
        unit->seq = seq_;
        for (auto& later : units_) {
            if (later.status != "accepted") continue;
            later.status = "skipped";
            later.finished_at = at;
            later.seq = seq_;
        }
        return true;
    });
}

void UnitLog::end() {
    {
        std::lock_guard lock(mutex_);
        ended_ = true;
    }
    wake_.notify_all();
}

std::vector<ServiceUnit> UnitLog::units() const {
    std::lock_guard lock(mutex_);
    return units_;
}

Json UnitLog::json() const {
    Json out = Json::array();
    for (const auto& unit : units()) out.push_back(unit.json());
    return out;
}

void UnitLog::follow(const std::function<bool(const Json& units)>& tell) {
    std::uint64_t told = 0;
    std::unique_lock lock(mutex_);
    while (true) {
        Json changed = Json::array();
        for (const auto& unit : units_) {
            if (unit.seq > told) changed.push_back(unit.json());
        }
        told = seq_;
        if (!changed.empty()) {
            lock.unlock();
            if (!tell(changed)) return;
            lock.lock();
            continue;
        }
        if (ended_) return;
        wake_.wait(lock);
    }
}

Json interrupted_units(const Json& units, long long now_ms) {
    Json out = units;
    for (auto& unit : out) {
        const std::string status = fields::text_or_empty(unit, "status");
        if (status != "accepted" && status != "running") continue;
        unit["status"] = status == "running" ? "failed" : "skipped";
        unit["finished_at"] = now_ms;
        if (status == "accepted") continue;
        unit["effect"] = "unknown";
        unit["error"] = error_json({"interrupted", false, "unknown"});
    }
    return out;
}

} // namespace excubitor::supervisor
