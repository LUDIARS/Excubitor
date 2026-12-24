// Domain: local-control
// Stage 3c-2d: AdoptedProcessReaper (adopted-process-reaper.test.ts). The retry limit (recovery
// starts count even when they succeed, reset once the service is seen alive), disabled services
// and restart_policy "no", the queue order against an operation already running for the same
// service, an adoption removed while the check waited, and close() during the periodic checks.
#include "lapilli/test/check.hpp"

#include "supervisor/adopted_reaper.hpp"

#include <lapilli/json.hpp>

#include <atomic>
#include <chrono>
#include <future>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>

namespace sv = excubitor::supervisor;
using lapilli::Json;
using namespace std::chrono_literals;

namespace {

Json service(const std::string& overrides = "{}") {
    Json base = lapilli::json::parse(R"({"code":"alpha","name":"Alpha","runtime":"node","disabled":false,"monitor_only":false,
        "depends_on":[],"autostart":false,"allow_hot_reload":false,"restart_policy":"always","max_restart":5,"required_env":[]})");
    const Json changes = lapilli::json::parse(overrides);
    for (const auto& item : changes.items()) base[item.key()] = item.value();
    return base;
}

/** Options with every hook set; tests change what they need. */
sv::AdoptedReaperOptions options(sv::TargetQueue& queue, std::atomic<int>& controls) {
    sv::AdoptedReaperOptions out;
    out.queue = &queue;
    out.service = [](const std::string&) { return std::optional<Json>(service()); };
    out.list_adopted = [] { return std::vector<std::string>{"alpha"}; };
    out.is_adopted = [](const std::string&) { return true; };
    out.should_recover = [](const std::string&) { return true; };
    out.validate_managed = [](const std::string&) { return false; };
    // A wrong actor shows up as a count far off the expected one.
    out.control = [&controls](const Json&, const std::string& actor) { controls += actor == "supervisor-adopted-recovery" ? 1 : 1000; };
    return out;
}

} // namespace

LAPILLI_TEST("reaper: a vanished adopted process is retried only up to max_restart") {
    sv::TargetQueue queue;
    std::atomic<int> controls{0};
    std::mutex mutex;
    std::set<std::string> adopted{"alpha"};
    auto opts = options(queue, controls);
    opts.service = [](const std::string&) { return std::optional<Json>(service(R"({"max_restart":2})")); };
    opts.list_adopted = [&] {
        std::lock_guard lock(mutex);
        return std::vector<std::string>(adopted.begin(), adopted.end());
    };
    opts.is_adopted = [&](const std::string& code) {
        std::lock_guard lock(mutex);
        return adopted.count(code) > 0;
    };
    opts.validate_managed = [&](const std::string&) {
        std::lock_guard lock(mutex);
        adopted.erase("alpha");
        return false;
    };
    sv::AdoptedProcessReaper reaper(opts);
    reaper.run_once();
    reaper.run_once();
    reaper.run_once();
    LAPILLI_CHECK_EQ(controls.load(), 2);
}

LAPILLI_TEST("reaper: disabled services and restart_policy no are not restarted") {
    sv::TargetQueue queue;
    std::atomic<int> controls{0};
    auto opts = options(queue, controls);
    const std::map<std::string, Json> services{
        {"disabled", service(R"({"code":"disabled","disabled":true,"restart_policy":"always"})")},
        {"no-restart", service(R"({"code":"no-restart","restart_policy":"no"})")},
    };
    opts.service = [&](const std::string& code) { return std::optional<Json>(services.at(code)); };
    opts.list_adopted = [] { return std::vector<std::string>{"disabled", "no-restart"}; };
    sv::AdoptedProcessReaper reaper(opts);
    reaper.run_once();
    LAPILLI_CHECK_EQ(controls.load(), 0);

    // Not in the catalog any more: nothing to start either.
    opts.service = [](const std::string&) { return std::optional<Json>(); };
    opts.list_adopted = [] { return std::vector<std::string>{"gone"}; };
    sv::AdoptedProcessReaper missing(opts);
    missing.run_once();
    LAPILLI_CHECK_EQ(controls.load(), 0);
}

LAPILLI_TEST("reaper: recovery waits behind an operation already running for the service") {
    sv::TargetQueue queue;
    std::atomic<int> controls{0};
    std::promise<void> started;
    std::promise<void> release;
    std::thread blocker([&] {
        queue.run("service:alpha", [&] {
            started.set_value();
            release.get_future().wait();
        });
    });
    started.get_future().wait();
    sv::AdoptedProcessReaper reaper(options(queue, controls));
    auto reap = std::async(std::launch::async, [&] { reaper.run_once(); });
    std::this_thread::sleep_for(50ms);
    LAPILLI_CHECK_EQ(controls.load(), 0);
    release.set_value();
    blocker.join();
    reap.get();
    LAPILLI_CHECK_EQ(controls.load(), 1);
}

LAPILLI_TEST("reaper: an adoption removed while the check waited is not restarted") {
    sv::TargetQueue queue;
    std::atomic<int> controls{0};
    std::atomic<int> validations{0};
    std::atomic<bool> adopted{true};
    std::promise<void> started;
    std::promise<void> release;
    std::thread blocker([&] {
        queue.run("service:alpha", [&] {
            started.set_value();
            release.get_future().wait();
        });
    });
    started.get_future().wait();
    auto opts = options(queue, controls);
    opts.is_adopted = [&](const std::string&) { return adopted.load(); };
    opts.validate_managed = [&](const std::string&) {
        ++validations;
        return false;
    };
    sv::AdoptedProcessReaper reaper(opts);
    auto reap = std::async(std::launch::async, [&] { reaper.run_once(); });
    std::this_thread::sleep_for(50ms);
    adopted = false;
    release.set_value();
    blocker.join();
    reap.get();
    LAPILLI_CHECK_EQ(validations.load(), 0);
    LAPILLI_CHECK_EQ(controls.load(), 0);
}

LAPILLI_TEST("reaper: successful recovery starts count toward the limit; seen alive resets it") {
    sv::TargetQueue queue;
    std::atomic<int> controls{0};
    auto opts = options(queue, controls);
    opts.service = [](const std::string&) { return std::optional<Json>(service(R"({"max_restart":2})")); };
    sv::AdoptedProcessReaper reaper(opts);
    for (int i = 0; i < 5; ++i) reaper.run_once();
    LAPILLI_CHECK_EQ(controls.load(), 2);
    LAPILLI_CHECK_EQ(reaper.retry_count("alpha"), 2);

    std::atomic<int> second{0};
    std::atomic<bool> healthy{false};
    auto again = options(queue, second);
    again.service = [](const std::string&) { return std::optional<Json>(service(R"({"max_restart":1})")); };
    again.validate_managed = [&](const std::string&) { return healthy.load(); };
    sv::AdoptedProcessReaper recovering(again);
    recovering.run_once();
    recovering.run_once();
    LAPILLI_CHECK_EQ(second.load(), 1);
    healthy = true;
    recovering.run_once();
    LAPILLI_CHECK_EQ(recovering.retry_count("alpha"), 0);
    healthy = false;
    recovering.run_once();
    LAPILLI_CHECK_EQ(second.load(), 2);
}

LAPILLI_TEST("reaper: a retry continues without a current adoption; a non-recovery target is forgotten") {
    sv::TargetQueue queue;
    std::atomic<int> controls{0};
    std::atomic<bool> listed{true};
    std::atomic<bool> wanted{true};
    auto opts = options(queue, controls);
    opts.list_adopted = [&] { return listed ? std::vector<std::string>{"alpha"} : std::vector<std::string>{}; };
    opts.is_adopted = [&](const std::string&) { return listed.load(); };
    opts.should_recover = [&](const std::string&) { return wanted.load(); };
    sv::AdoptedProcessReaper reaper(opts);
    reaper.run_once();
    listed = false; // the recovery start failed: no adoption, but the retry entry remains
    reaper.run_once();
    LAPILLI_CHECK_EQ(controls.load(), 2);
    wanted = false;
    reaper.run_once();
    LAPILLI_CHECK_EQ(reaper.retry_count("alpha"), 0);
    LAPILLI_CHECK_EQ(controls.load(), 2);
}

LAPILLI_TEST("reaper: errors are reported per service; close stops the periodic checks") {
    sv::TargetQueue queue;
    std::atomic<int> controls{0};
    std::mutex mutex;
    std::vector<std::string> errors;
    auto opts = options(queue, controls);
    opts.control = [](const Json&, const std::string&) { throw std::runtime_error("spawn failed"); };
    opts.on_error = [&](const std::string& message, const std::optional<std::string>& code) {
        std::lock_guard lock(mutex);
        errors.push_back(code.value_or("-") + ":" + message);
    };
    sv::AdoptedProcessReaper failing(opts);
    failing.run_once();
    LAPILLI_CHECK_EQ(errors.size(), std::size_t{1});
    LAPILLI_CHECK_EQ(errors[0], std::string("alpha:spawn failed"));

    std::atomic<int> refreshes{0};
    auto periodic = options(queue, controls);
    periodic.list_adopted = [] { return std::vector<std::string>{}; };
    periodic.refresh_catalog = [&] { ++refreshes; };
    periodic.interval = 20ms;
    sv::AdoptedProcessReaper reaper(periodic);
    reaper.start();
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (refreshes.load() == 0 && std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(5ms);
    reaper.close();
    const int after_close = refreshes.load();
    LAPILLI_CHECK(after_close >= 1);
    std::this_thread::sleep_for(100ms);
    LAPILLI_CHECK_EQ(refreshes.load(), after_close);
}
