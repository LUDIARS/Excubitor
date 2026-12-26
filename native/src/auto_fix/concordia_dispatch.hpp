// Domain: auto-fix
// A crash of Anatomia handed to Concordia as a repair task (src/auto_fix/concordia-dispatch.ts and
// concordia-dispatch-loop.ts). Every 30 seconds the open error tasks are read: a fatal one of Anatomia, or one from
// its log in the last ten minutes that speaks of a crash, is asked of Concordia once (POST /v1/delegation/invoke);
// what failed is tried again after 10 s, 20 s, ... 5 min. Before each try Concordia is asked whether it has the task
// already, so a lost answer never starts a second one. The tasks the supervisor opens when a service reached its restart
// limit are found here too.
// Other than Node: with EXCUBITOR_CONCORDIA_CRASH_WORKFLOW=0, or for a task that is no crash, Concordia is not asked at
// all; a note that is the same as the last one is not written again.
#pragma once

#include "common/env.hpp"
#include "db/shared_database.hpp"

#include <lapilli/http/client.hpp>
#include <lapilli/json.hpp>

#include <functional>
#include <optional>
#include <string>

namespace excubitor::auto_fix {

struct Crash {
    std::string error_task_id;
    lapilli::Json service;
    std::string severity;
    std::string summary;
    std::string log_excerpt;
};

/** shouldDispatchCrashToConcordia, for a task from the log. */
bool is_anatomia_crash(const Crash& crash);
/** buildConcordiaInvokeBody. Throws std::runtime_error when the service has no cwd. */
lapilli::Json invoke_body(const Crash& crash, const env::Reader& env);

struct ConcordiaDispatcherDeps {
    db::SharedDatabase* database = nullptr;
    const env::Reader* env = nullptr;
    std::function<lapilli::http::ClientResponse(const lapilli::http::ClientRequest&)> fetch;
    std::function<long long()> now_ms;
    std::function<void(int level, const std::string& message, const lapilli::Json& fields)> log;
};

class ConcordiaDispatcher {
public:
    explicit ConcordiaDispatcher(ConcordiaDispatcherDeps deps) : deps_(std::move(deps)) {}

    /** retryPendingConcordiaDispatches: how many tasks Concordia has now. */
    int retry_pending(const lapilli::Json& catalog);
    /** maybeDispatchCrashFixToConcordia: true when Concordia took it. */
    bool dispatch(const Crash& crash);

private:
    enum class Known { found, not_found, unavailable };
    Known reconcile(const std::string& task_id);
    lapilli::http::ClientRequest request(const std::string& path) const;
    void mark(const std::string& task_id, const std::string& state, const std::string& note, const std::optional<std::string>& run_id);
    void mark_failure(const std::string& task_id, const std::string& note);

    ConcordiaDispatcherDeps deps_;
};

} // namespace excubitor::auto_fix
