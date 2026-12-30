// Domain: local-control
// @spec Excubitor の C++ 移行 (native/) / 段3の分け方
// LocalControlSupervisor.dispatch (src/local-control/supervisor.ts) for threads: readiness and
// closing gates, the daily-update exclusion, operation_id replay from the state file, one
// in-flight execution per operation_id, per-target serialisation, and the prepare/commit split
// of Excubitor stop/restart (the commit runs after its acknowledgement is written).
//
// What an operation does is the Host's: the service control (control/manager.ts) and the
// Excubitor backend (excubitor-backend.ts) come in later steps of stage 3.
#pragma once

#include "supervisor/request.hpp"
#include "supervisor/state_store.hpp"
#include "supervisor/target_queue.hpp"
#include "supervisor/unit_operations.hpp"

#include <chrono>
#include <condition_variable>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>

namespace excubitor::supervisor {

/** A response, and what to run once it has been written to the client (afterReply). */
struct Dispatch {
    Json response;
    std::function<void()> after_reply;
};

struct Host {
    /** executeService: the whole response for a service request. A throw becomes OPERATION_FAILED. */
    std::function<Json(const Request&)> execute_service;
    /** The Excubitor status payload after start / stop / restart / status. A throw becomes OPERATION_FAILED. */
    std::function<Json(const std::string& action)> excubitor;
    std::function<bool(const Request&)> owns_schedule;
    std::function<Json(const Request&)> save_schedule;
    /** A version 2 request, once it passed the gates every request passes. Empty: this supervisor has no units to tell. */
    std::function<Json(const Request&, TargetQueue&, const TellUnits&)> operate;
    /** activeDailyRun() !== null. */
    std::function<bool()> daily_update_active = [] { return false; };
    /** new Date().toISOString(). */
    std::function<std::string()> now;
    std::function<void(const std::string&)> log_error = [](const std::string&) {};
};

/** Thread-safety: thread-safe. Reentrancy: Host runs without the lock held but, status of Excubitor aside, inside its target's turn: it must not dispatch() to that target. */
class Dispatcher {
public:
    Dispatcher(StateStore& state, Host host);

    /** Requests wait until ready (or a startup failure, which every request then reports). */
    void mark_ready();
    void fail_startup(const std::string& message);
    /** Service requests also wait for the first catalog reconciliation. */
    void mark_catalog_ready();

    /** server.ts handler. May throw (a failed acceptance write); the server answers INTERNAL_ERROR. */
    Dispatch dispatch(const Request& request, const TellUnits& tell = {});

    /** close() begins: new requests get SUPERVISOR_CLOSING, deferred commits are dropped. */
    void begin_close();
    /** drainOperations within `timeout`; false when something is still running. */
    bool drain_for(std::chrono::milliseconds timeout);

    [[nodiscard]] bool closing() const;

    /** The per-target queue (the adopted-process reaper queues its recoveries here too). */
    TargetQueue& operations() { return operations_; }

private:
    struct Inflight {
        std::string target_key;
        std::string action;
        std::string dispatch;
        std::shared_future<Dispatch> result;
    };

    void wait_ready();
    void wait_catalog_ready();
    Dispatch begin_dispatch(const Request& request, const std::string& key);
    Dispatch commit_deferred(const Request& request, const std::string& key);
    Json execute_recorded(const Request& request);
    Json execute(const Request& request);
    Json failed(const Request& request, const std::string& code, const std::string& message) const;

    StateStore& state_;
    Host host_;
    TargetQueue operations_;

    mutable std::mutex mutex_;
    std::condition_variable changed_;
    bool ready_ = false;
    bool catalog_ready_ = false;
    std::optional<std::string> startup_error_;
    bool closing_ = false;
    std::map<std::string, std::shared_ptr<Inflight>> inflight_;
    std::set<std::string> committed_deferred_;
    int running_deferred_ = 0;
};

} // namespace excubitor::supervisor
