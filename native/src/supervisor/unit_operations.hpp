// Domain: local-control
// @spec サービスの操作の単位 / 受け方
// The version 2 side of the supervisor: a service's start, stop or restart told unit by unit.
//   - a second operation on the service, or on a service of the same checkout, is refused, not queued
//   - the same operation_id joins the work under way, or reads its answer again
//   - the work goes on when the client is gone, and a slow client holds up no one else
#pragma once

#include "supervisor/request.hpp"
#include "supervisor/target_queue.hpp"
#include "supervisor/unit_log.hpp"
#include "supervisor/unit_store.hpp"

#include <functional>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

namespace excubitor::supervisor {

/** The units that changed; false: no one listens any more. */
using TellUnits = std::function<bool(const Json& units)>;

struct UnitOperationsDeps {
    UnitStore* store = nullptr;
    /** ServiceExecutor::operate. A throw becomes OPERATION_FAILED. */
    std::function<Json(const Request&, UnitLog&)> execute;
    /** The checkout the service is built in; nullopt when it has none. */
    std::function<std::optional<std::string>(const std::string& code)> checkout;
    std::function<long long()> now_ms;
    std::function<void(const std::string&)> log_error = [](const std::string&) {};
};

/** The answer of an operation that was under way when the supervisor stopped. */
Json interrupted_response(const UnitRecord& record);

/** Thread-safety: thread-safe. Reentrancy: UnitOperationsDeps is called without the lock held but, `execute`, inside the service's turn: it must not run() that service. */
class UnitOperations {
public:
    explicit UnitOperations(UnitOperationsDeps deps) : deps_(std::move(deps)) {}

    /** Blocks until the operation is over and returns its answer; `tell` hears of the units meanwhile. */
    Json run(const Request& request, TargetQueue& queue, const TellUnits& tell);

private:
    struct Running {
        Running(UnitRecord given, std::function<long long()> now_ms, std::function<void()> changed) : record(std::move(given)), units(std::move(now_ms), std::move(changed)) {}
        UnitRecord record;
        UnitLog units;
        std::shared_future<Json> answer;
    };

    Json work(const Request& request, UnitLog& units);
    void keep(const std::string& operation_id, const std::function<void()>& write) const;

    UnitOperationsDeps deps_;
    std::mutex mutex_;
    std::map<std::string, std::shared_ptr<Running>> running_;
};

} // namespace excubitor::supervisor
