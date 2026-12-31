// Domain: update
#include "daily/daily_transaction.hpp"

#include "daily/daily_store.hpp"

#include <algorithm>
#include <exception>
#include <future>
#include <stdexcept>
#include <thread>

namespace excubitor::daily {
namespace {

using namespace std::chrono_literals;

std::string code_of(const Json& service) {
    const auto found = service.find("code");
    return found != service.end() && found->is_string() ? found->get<std::string>() : std::string();
}

/** The field as JSON, null when absent (undefined and undefined compare equal, as in Node). */
Json field(const Json& service, const char* key) {
    const auto found = service.find(key);
    return found == service.end() ? Json(nullptr) : *found;
}

bool contains(const Json& list, const std::string& code) {
    if (!list.is_array()) return false;
    return std::any_of(list.begin(), list.end(), [&](const Json& item) { return item.is_string() && item.get<std::string>() == code; });
}

std::string message_of(const std::exception_ptr& error) {
    try {
        std::rethrow_exception(error);
    } catch (const std::exception& e) {
        return e.what();
    } catch (...) {
        return "Unknown update error";
    }
}

} // namespace

void wait_daily_healthy(const std::vector<Json>& services, const DailyRuntime& runtime, const WaitHealthyOptions& options) {
    const auto now = [&] { return options.now ? options.now() : std::chrono::steady_clock::now(); };
    const auto deadline = now() + options.timeout;
    int consecutive = 0;
    do {
        bool healthy = true;
        for (const auto& service : services) healthy = runtime.healthy(service) && healthy;
        consecutive = healthy ? consecutive + 1 : 0;
        if (consecutive >= 3) return;
        if (options.sleep) {
            options.sleep(options.interval);
        } else {
            std::this_thread::sleep_for(options.interval);
        }
    } while (now() < deadline);
    throw std::runtime_error("startup health verification failed");
}

DailyTransaction::DailyTransaction(DailyTransactionDeps deps) : deps_(std::move(deps)) {
    const DailyCommand command = deps_.command;
    if (!deps_.build) deps_.build = [command](const std::string& path, const Json& services) { build_daily_repository(path, services, command); };
    if (!deps_.prepare) deps_.prepare = [command](const std::string& path) { return prepare_repository(path, command); };
    if (!deps_.assert_expected) {
        deps_.assert_expected = [command](const std::string& path, const std::string& branch, const std::vector<std::string>& hashes) {
            assert_expected_repository(path, branch, hashes, command);
        };
    }
    if (!deps_.save) deps_.save = [](const Json&) {};
    if (!deps_.wait_healthy) {
        const DailyRuntime runtime = deps_.runtime;
        deps_.wait_healthy = [runtime](const std::vector<Json>& services) { wait_daily_healthy(services, runtime); };
    }
}

void DailyTransaction::update(const DailyRepository& repository, Json& run) {
    const PreparedRepository prepared = deps_.prepare(repository.path);
    if (prepared.before == prepared.after) {
        add_daily_event(run, repository.path, "unchanged", "Already current");
        deps_.save(run);
        return;
    }
    Json running = Json::array();
    for (const auto& service : repository.services) {
        if (deps_.runtime.running(service)) running.push_back(code_of(service));
    }
    Json checkpoint = Json::object();
    checkpoint["branch"] = prepared.branch;
    checkpoint["before"] = prepared.before;
    checkpoint["after"] = prepared.after;
    checkpoint["path"] = repository.path;
    checkpoint["services"] = repository.services;
    checkpoint["running"] = running;
    checkpoint["phase"] = "prepared";
    run["checkpoint"] = checkpoint;
    deps_.save(run);
    const auto live = [&](const Json& services) {
        std::vector<Json> out;
        for (const auto& service : services) {
            if (contains(running, code_of(service))) out.push_back(service);
        }
        return out;
    };
    try {
        phase(run, "stopping");
        stop(live(repository.services));
        deps_.assert_expected(repository.path, prepared.branch, {prepared.before});
        phase(run, "updating");
        deps_.command("git", {"merge", "--ff-only", prepared.after}, repository.path, kDefaultCommandTimeout, false);
        submodules(repository.path);
        const Json catalog = deps_.runtime.catalog();
        Json services = Json::array();
        for (const auto& service : repository.services) {
            const std::string code = code_of(service);
            const Json* updated = nullptr;
            if (catalog.contains("services") && catalog["services"].is_array()) {
                for (const auto& item : catalog["services"]) {
                    if (code_of(item) == code) {
                        updated = &item;
                        break;
                    }
                }
            }
            if (updated == nullptr || (field(*updated, "disabled") == Json(true) && contains(running, code))) {
                throw std::runtime_error("updated service unavailable: " + code);
            }
            // A moved service would change a second repository outside this transaction.
            if (field(*updated, "cwd") != field(service, "cwd") || field(*updated, "compose_file") != field(service, "compose_file") ||
                field(*updated, "runtime") != field(service, "runtime")) {
                throw std::runtime_error("service deployment location changed: " + code);
            }
            services.push_back(*updated);
        }
        phase(run, "building");
        if (!services.empty()) deps_.build(repository.path, services);
        deps_.assert_expected(repository.path, prepared.branch, {prepared.after});
        phase(run, "starting");
        start(live(services));
        add_daily_event(run, repository.path, "updated", prepared.before + " -> " + prepared.after);
        const bool self = std::any_of(services.begin(), services.end(), [](const Json& service) { return code_of(service) == "excubitor"; });
        if (self) {
            add_daily_event(run, repository.path, "supervisor-restart-required",
                            "Backend and viewer updated. The recovery supervisor remains at its running version until the installed OS "
                            "service is restarted.");
        }
        run["checkpoint"] = nullptr;
        deps_.save(run);
    } catch (...) {
        add_daily_event(run, repository.path, "update-failed", message_of(std::current_exception()));
        deps_.save(run);
        rollback(run);
    }
}

void DailyTransaction::rollback(Json& run) {
    if (!run.contains("checkpoint") || !run["checkpoint"].is_object()) return;
    phase(run, "rollback");
    const Json checkpoint = run["checkpoint"];
    const std::string path = checkpoint.value("path", std::string());
    std::vector<Json> live;
    for (const auto& service : checkpoint["services"]) {
        if (contains(checkpoint["running"], code_of(service))) live.push_back(service);
    }
    stop(live);
    deps_.assert_expected(path, checkpoint.value("branch", std::string()),
                          {checkpoint.value("before", std::string()), checkpoint.value("after", std::string())});
    deps_.command("git", {"reset", "--keep", checkpoint.value("before", std::string())}, path, kDefaultCommandTimeout, false);
    submodules(path);
    // Reload the global env and the registry from the restored catalog; start the captured definitions.
    deps_.runtime.catalog();
    if (!checkpoint["services"].empty()) deps_.build(path, checkpoint["services"]);
    try {
        start(live);
    } catch (...) {
        stop(live);
        throw;
    }
    add_daily_event(run, path, "rolled-back", checkpoint.value("before", std::string()));
    run["checkpoint"] = nullptr;
    deps_.save(run);
}

void DailyTransaction::phase(Json& run, const std::string& phase) {
    if (run.contains("checkpoint") && run["checkpoint"].is_object()) run["checkpoint"]["phase"] = phase;
    deps_.save(run);
}

void DailyTransaction::submodules(const std::string& path) {
    deps_.command("git", {"submodule", "sync", "--recursive"}, path, 180000ms, false);
    deps_.command("git", {"submodule", "update", "--init", "--recursive"}, path, 600000ms, false);
}

void DailyTransaction::stop(const std::vector<Json>& services) {
    // Every stop is tried before a failure propagates, so one failure leaves no sibling running.
    std::vector<std::future<void>> stops;
    for (const auto& service : services) {
        stops.push_back(std::async(std::launch::async, [this, service] { deps_.runtime.stop(service); }));
    }
    std::exception_ptr first;
    for (auto& stopping : stops) {
        try {
            stopping.get();
        } catch (...) {
            if (!first) first = std::current_exception();
        }
    }
    if (first) std::rethrow_exception(first);
}

void DailyTransaction::start(const std::vector<Json>& services) {
    for (const auto& service : services) deps_.runtime.start(service);
    if (!services.empty()) deps_.wait_healthy(services);
}

} // namespace excubitor::daily
