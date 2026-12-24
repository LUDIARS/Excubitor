// Domain: intrusion
// The guard of the public entrance put together (src/intrusion/runtime.ts, route-guard.ts): settings, proofs of the origins, the
// record, the daily defense watch, the gateway. Starting asks Cloudflare and can take half a minute; when anything is wrong it
// throws, because an entrance that is not guarded must not look like one that is.
#pragma once

#include "cf_tunnel/cloudflare.hpp"
#include "common/env.hpp"
#include "intrusion/access_log.hpp"
#include "intrusion/gateway.hpp"
#include "intrusion/guard.hpp"
#include "intrusion/store.hpp"
#include "intrusion/tunnel_rules.hpp"
#include "security_defense/defense.hpp"

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace excubitor::intrusion {

struct RuntimeOptions {
    std::function<Json()> catalog;
    const env::Reader* env = nullptr;
    std::string root;
    std::string logs_root;
    /** The host names the administrator lets the Cloudflare broker change. */
    std::function<std::vector<std::string>()> allowed_hosts;
    /** The Vault's values of these names. */
    std::function<Json(const std::vector<std::string>& names)> vault_values;
    cf_tunnel::Fetch fetch;
    /** A Discord message; throws when it did not arrive. */
    std::function<void(const std::string& webhook, const std::string& message)> send;
    std::function<monitor::ProcessSnapshotPtr()> processes;
    std::function<std::optional<netwatch::NetwatchSnapshot>()> network;
    std::function<long long()> now_ms;
    std::function<std::string()> new_id;
    std::function<void(const std::string& logger, int level, const std::string& message, const Json& fields)> log;
};

/** Thread-safety: thread-safe (the reads, once started() is true, and cancel()), except start() and stop(), which are the owner's. Reentrancy: never stop() from RuntimeOptions, it waits for those threads. */
class Runtime {
public:
    /** Reads the settings. Throws when they are wrong. */
    explicit Runtime(RuntimeOptions options);
    ~Runtime();

    [[nodiscard]] bool configured() const { return config_.has_value(); }
    /** Nothing to do without settings. Throws. */
    void start();
    /** Makes a start on another thread give up; stop() comes after that thread has ended. */
    void cancel() { cancel_ = true; }
    void stop();

    /** GET /api/v1/intrusion */
    [[nodiscard]] Json status();
    /** POST /api/v1/intrusion/verify: reads the tunnels again. Throws. */
    [[nodiscard]] Json verify();
    /** Null until it has started. */
    [[nodiscard]] security_defense::Defense* defense();
    /** Throws when a guarded host name would no longer lead to the gateway. */
    void check_route(const std::string& hostname, const std::string& service);

private:
    /** Cloudflare, with this long for everything asked through it. */
    [[nodiscard]] TunnelControl tunnels(std::chrono::milliseconds time) const;
    void start_parts();
    [[nodiscard]] std::unique_ptr<Guard> make_guard(const std::string& webhook, bool unclean);
    [[nodiscard]] bool started() const;

    RuntimeOptions options_;
    std::optional<Config> config_;
    int port_ = 0;
    std::set<std::string> management_;
    cf_tunnel::Credentials credentials_;
    std::atomic<bool> cancel_{false};

    std::unique_ptr<IntrusionStore> store_;
    std::unique_ptr<security_defense::Defense> defense_;
    std::unique_ptr<EvidenceLog> evidence_;
    std::unique_ptr<UserAccessLog> visits_;
    std::unique_ptr<Guard> guard_;
    std::unique_ptr<Gateway> gateway_;
    mutable std::mutex mutex_;
    bool started_ = false;
    /** It was started whole, and its end is to be recorded. */
    bool ran_ = false;
};

} // namespace excubitor::intrusion
