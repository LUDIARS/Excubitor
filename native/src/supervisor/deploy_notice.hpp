// Domain: local-control
// @spec サービスデプロイ検知イベント
// When a service comes up on another commit than last time, Concordia is told (POST
// /v1/events/service-deployed). The notice is written down together with the commit, sent from a thread of
// its own, and sent again until Concordia takes it, also after a restart of the supervisor. Concordia knows
// a notice by its service and commit, so one that arrives twice is posted once.
#pragma once

#include "common/env.hpp"
#include "db/shared_database.hpp"

#include <lapilli/http/client.hpp>
#include <lapilli/json.hpp>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

namespace excubitor::supervisor {

using lapilli::Json;

struct ServiceDeployed {
    std::string code;
    std::optional<std::string> git_hash;
    std::string version;
    /** ISO 8601 */
    std::string started_at;
    long long restart_count = 0;
};

/** The hash of the start before, when it was another one; writes the new one and its notice down as one. */
std::optional<std::string> record_deployment(db::SharedDatabase& database, const ServiceDeployed& deployed);

/** concordia-endpoint.ts: EXCUBITOR_CONCORDIA_URL / _TIMEOUT_MS / _DISPATCH_TOKEN. */
lapilli::http::ClientRequest concordia_request(const env::Reader& env, const std::string& path, const Json& body);

struct DeployNoticeTimes {
    /** The wait after a round that left something; doubles up to the last. */
    std::chrono::milliseconds first_wait = std::chrono::seconds(5);
    std::chrono::milliseconds last_wait = std::chrono::minutes(5);
    /** A notice this old is no news any more: it is given up. */
    std::chrono::milliseconds keep = std::chrono::hours(24 * 7);
};

/** Thread-safety: thread-safe (service_started()). Reentrancy: fetch and log are called without a lock held, from the notifier's thread. */
class DeployNotifier {
public:
    using Fetch = std::function<lapilli::http::ClientResponse(const lapilli::http::ClientRequest&)>;
    using Log = std::function<void(int level, const std::string& message, const Json& fields)>;

    /** Starts with what the run before left. `database` and `env` outlive this object. */
    DeployNotifier(db::SharedDatabase& database, const env::Reader& env, Fetch fetch, Log log, DeployNoticeTimes times = DeployNoticeTimes());
    /** Breaks off the call on its way; its notice stays written down. */
    ~DeployNotifier();
    DeployNotifier(const DeployNotifier&) = delete;
    DeployNotifier& operator=(const DeployNotifier&) = delete;

    /** Writes the commit and the notice down here; the call to Concordia runs on the notifier's thread. Never throws. */
    void service_started(const ServiceDeployed& deployed);

private:
    struct Notice {
        std::int64_t id = 0;
        std::string code;
        std::string body;
        std::int64_t created_at = 0;
    };

    void run();
    /** Sends what waits, the oldest first: whether nothing is left. */
    bool send_waiting();
    /** Whether Concordia could be reached at all. */
    bool send(const Notice& notice);
    void forget(const Notice& notice);
    void warn(const Notice& notice, const std::string& message, const std::string& error);

    db::SharedDatabase& database_;
    const env::Reader& env_;
    const Fetch fetch_;
    const Log log_;
    const DeployNoticeTimes times_;
    /** What was last said of a notice, so that the same failure is logged once. The notifier's thread alone. */
    std::map<std::int64_t, std::string> told_;
    std::atomic<bool> closing_ = false;
    std::mutex mutex_;
    std::condition_variable wake_;
    bool fresh_ = true;
    std::thread thread_;
};

} // namespace excubitor::supervisor
