// Domain: session-run
// One attempt from the order to its result (spec/feature/session-runner.md): claim, start, report, stop, count what is left, finish.
// The ledger (Concordia, spec/feature/session-runs.md) decides; without its permission nothing starts, and nothing starts twice.
// Everything outside comes through RunnerPorts, so that the tests need no network, no clock and no process.
#pragma once

#include "session_run/plan.hpp"
#include "session_run/product.hpp"

#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace excubitor::session_run {

struct CcAnswer {
    /** 0: there was no answer. */
    int status = 0;
    std::string body;
    /** Without an answer: whether the request may have arrived all the same. */
    bool maybe_arrived = true;
};

struct HealthSeen {
    int http_status = 0;
    /** The body said `ok: true`. */
    bool ok = false;
};

struct RunnerPorts {
    /** POST to Cc. `bearer` may be empty. Throws nothing. */
    std::function<CcAnswer(const std::string& path, const std::string& bearer, const std::string& body)> post;
    std::function<HealthSeen(const std::string& url)> health;
    /** Throws std::runtime_error. */
    std::function<std::unique_ptr<Product>(const ProductStart& start)> start;
    /** SHA-256 in lower-case hex. Throws std::exception when the file cannot be read. */
    std::function<std::string(const std::string& path)> digest;
    /** Puts a long text of the input where only this attempt looks. Throws std::exception. Unset when the product takes none. */
    KeepText keep_text;
    std::function<std::chrono::milliseconds()> wall_clock;
    std::function<std::chrono::milliseconds()> steady_clock;
    std::function<void(std::chrono::milliseconds)> sleep;
    /** This PC is asking the runner to end. */
    std::function<bool()> stopping;
    /** Never given a key, an input value or a body. */
    std::function<void(const std::string& line)> log;
};

struct RunnerSettings {
    std::chrono::milliseconds report_every{std::chrono::seconds(15)};
    std::chrono::milliseconds look_every{200};
    /** Later than this the ledger has let the key lapse anyway. */
    std::chrono::milliseconds claim_within{std::chrono::minutes(15)};
    std::chrono::milliseconds finish_within{std::chrono::hours(6)};
    /** When this PC is ending the runner. */
    std::chrono::milliseconds finish_when_stopping{std::chrono::seconds(60)};
    std::chrono::milliseconds first_retry{1000};
    std::chrono::milliseconds last_retry{std::chrono::seconds(60)};
};

enum class RunnerEnd {
    /** The ledger has the result (or had it already). */
    recorded,
    /** The ledger did not permit it; nothing was started. */
    not_granted,
    /** The ledger would not take the result, or could not be reached to the end. A person has to look. */
    not_recorded,
};

/** `product` is the entry of the order. `executable_sha256` was measured before the order was accepted. */
RunnerEnd run_attempt(const Order& order, const ProductEntry& product, const std::string& executable_sha256, const std::string& log_file, const lapilli::process::EnvList& own_env, const RunnerPorts& ports,
                      const RunnerSettings& settings = {}, const std::string& files_dir = {});

/** Of a health answer's body. */
bool says_ok(const std::string& body);

} // namespace excubitor::session_run
