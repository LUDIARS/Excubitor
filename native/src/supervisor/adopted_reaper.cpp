// Domain: local-control
#include "supervisor/adopted_reaper.hpp"

#include <algorithm>
#include <cmath>
#include <exception>
#include <set>
#include <utility>

namespace excubitor::supervisor {
namespace {

using lapilli::Json;

constexpr const char* kRecoveryActor = "supervisor-adopted-recovery";

bool truthy(const Json& service, const char* key) {
    const auto found = service.find(key);
    if (found == service.end() || found->is_null()) return false;
    if (found->is_boolean()) return found->get<bool>();
    if (found->is_number()) return found->get<double>() != 0;
    if (found->is_string()) return !found->get<std::string>().empty();
    return true;
}

/** Math.max(0, Math.trunc(service.max_restart)). */
int max_restart(const Json& service) {
    const auto found = service.find("max_restart");
    if (found == service.end() || !found->is_number()) return 0;
    const double value = std::trunc(found->get<double>());
    if (!(value > 0)) return 0;
    return value > 1e9 ? 1000000000 : static_cast<int>(value);
}

} // namespace

AdoptedProcessReaper::AdoptedProcessReaper(AdoptedReaperOptions options) : options_(std::move(options)) {}

AdoptedProcessReaper::~AdoptedProcessReaper() { close(); }

void AdoptedProcessReaper::start() {
    std::lock_guard lock(mutex_);
    if (!stopped_) return;
    stopped_ = false;
    thread_ = std::thread([this] { loop(); });
}

void AdoptedProcessReaper::close() {
    {
        std::lock_guard lock(mutex_);
        stopped_ = true;
    }
    wake_.notify_all();
    if (thread_.joinable()) thread_.join();
    std::lock_guard lock(mutex_);
    retry_counts_.clear();
}

void AdoptedProcessReaper::loop() {
    while (true) {
        {
            std::unique_lock lock(mutex_);
            if (wake_.wait_for(lock, options_.interval, [this] { return stopped_; })) return;
        }
        try {
            run_once();
        } catch (const std::exception& error) {
            report(error.what(), std::nullopt);
        } catch (...) {
            report("unknown error", std::nullopt);
        }
    }
}

void AdoptedProcessReaper::run_once() {
    options_.refresh_catalog();
    std::set<std::string> retry_candidates;
    {
        std::lock_guard lock(mutex_);
        for (const auto& entry : retry_counts_) retry_candidates.insert(entry.first);
    }
    std::set<std::string> candidates(retry_candidates);
    for (const std::string& code : options_.list_adopted()) candidates.insert(code);

    std::vector<std::thread> workers;
    workers.reserve(candidates.size());
    for (const std::string& code : candidates) {
        const bool retrying = retry_candidates.count(code) > 0;
        workers.emplace_back([this, code, retrying] {
            try {
                options_.queue->run("service:" + code, [&] {
                    // An explicit stop may remove the adopted entry while this check is queued.
                    // Only retry entries may recover without a current adoption.
                    if (!retrying && !options_.is_adopted(code)) return;
                    if (!options_.should_recover(code)) {
                        std::lock_guard lock(mutex_);
                        retry_counts_.erase(code);
                        return;
                    }
                    reap(code);
                });
            } catch (const std::exception& error) {
                report(error.what(), code);
            } catch (...) {
                report("unknown error", code);
            }
        });
    }
    for (std::thread& worker : workers) worker.join();
}

void AdoptedProcessReaper::reap(const std::string& code) {
    if (options_.validate_managed(code)) {
        std::lock_guard lock(mutex_);
        retry_counts_.erase(code);
        return;
    }

    const std::optional<Json> service = options_.service(code);
    const bool never = service && service->contains("restart_policy") && service->at("restart_policy") == "no";
    if (!service || truthy(*service, "disabled") || never) {
        std::lock_guard lock(mutex_);
        retry_counts_.erase(code);
        return;
    }

    {
        std::lock_guard lock(mutex_);
        const int attempts = retry_counts_.count(code) ? retry_counts_.at(code) : 0;
        if (attempts >= max_restart(*service)) return;
        retry_counts_[code] = attempts + 1;
    }
    options_.control(*service, kRecoveryActor);
}

int AdoptedProcessReaper::retry_count(const std::string& code) const {
    std::lock_guard lock(mutex_);
    const auto found = retry_counts_.find(code);
    return found == retry_counts_.end() ? 0 : found->second;
}

void AdoptedProcessReaper::report(const std::string& message, const std::optional<std::string>& code) const {
    if (options_.on_error) options_.on_error(message, code);
}

} // namespace excubitor::supervisor
