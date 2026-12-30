// Domain: local-control
// @spec Excubitor の C++ 移行 (native/) / 段3の分け方
#include "supervisor/dispatcher.hpp"

#include "supervisor/response.hpp"

#include <exception>

namespace excubitor::supervisor {
namespace {

bool is_deferred_excubitor(const Request& request) {
    return !request.is_service() && (request.action == "restart" || request.action == "stop");
}

std::string message_of(std::exception_ptr error) {
    try {
        std::rethrow_exception(std::move(error));
    } catch (const std::exception& caught) {
        return caught.what();
    } catch (...) {
        return "unknown error";
    }
}

} // namespace

Dispatcher::Dispatcher(StateStore& state, Host host) : state_(state), host_(std::move(host)) {}

void Dispatcher::mark_ready() {
    {
        std::lock_guard lock(mutex_);
        ready_ = true;
    }
    changed_.notify_all();
}

void Dispatcher::fail_startup(const std::string& message) {
    {
        std::lock_guard lock(mutex_);
        startup_error_ = message;
        ready_ = true;
        catalog_ready_ = true;
    }
    changed_.notify_all();
}

void Dispatcher::mark_catalog_ready() {
    {
        std::lock_guard lock(mutex_);
        catalog_ready_ = true;
    }
    changed_.notify_all();
}

void Dispatcher::begin_close() {
    {
        std::lock_guard lock(mutex_);
        closing_ = true;
        // Release requests still waiting for startup so they answer SUPERVISOR_CLOSING.
        ready_ = true;
        catalog_ready_ = true;
    }
    changed_.notify_all();
}

bool Dispatcher::closing() const {
    std::lock_guard lock(mutex_);
    return closing_;
}

void Dispatcher::wait_ready() {
    std::unique_lock lock(mutex_);
    changed_.wait(lock, [this] { return ready_; });
}

void Dispatcher::wait_catalog_ready() {
    std::unique_lock lock(mutex_);
    changed_.wait(lock, [this] { return catalog_ready_; });
}

Json Dispatcher::failed(const Request& request, const std::string& code, const std::string& message) const {
    return failed_response(request.operation_id, code, message);
}

Dispatch Dispatcher::dispatch(const Request& request, const TellUnits& tell) {
    wait_ready();
    {
        std::lock_guard lock(mutex_);
        if (startup_error_) return {failed(request, "SUPERVISOR_START_FAILED", *startup_error_), {}};
        if (closing_) return {failed(request, "SUPERVISOR_CLOSING", "local-control supervisor is closing"), {}};
    }
    if (request.action=="daily-save" && (!host_.owns_schedule || !host_.owns_schedule(request)))
        return {failed(request,"OWNER_REQUIRED","supervised backend required"),{}};
    if (request.action != "status" && host_.daily_update_active()) {
        const char* code = request.version == kUnitProtocolVersion ? "DAILY_UPDATE_ACTIVE" : "OPERATION_FAILED";
        return {failed(request, code, "Daily repository update is active; retry after it finishes"), {}};
    }
    if (request.is_service()) {
        wait_catalog_ready();
        if (closing()) return {failed(request, "SUPERVISOR_CLOSING", "local-control supervisor is closing"), {}};
    }
    if (request.version == kUnitProtocolVersion) {
        if (!host_.operate) return {failed(request, "INVALID_REQUEST", "protocol version 2 is not served here"), {}};
        return {host_.operate(request, operations_, tell), {}};
    }
    const std::string key = request.target_key();
    if (request.dispatch == "commit") return commit_deferred(request, key);
    if (request.dispatch == "prepare" && !is_deferred_excubitor(request)) {
        return {failed(request, "PREPARE_NOT_SUPPORTED", "prepare is supported only for Excubitor stop/restart"), {}};
    }
    if (request.action == "status") {
        auto read_status = [&]() -> Json {
            try {
                return execute(request);
            } catch (...) {
                return failed(request, "OPERATION_FAILED", message_of(std::current_exception()));
            }
        };
        // Excubitor status is an in-memory snapshot and stays available while a restart holds the queue.
        return {request.is_service() ? operations_.run(key, read_status) : read_status(), {}};
    }

    if (const std::optional<OperationRecord> persisted = state_.get_operation(request.operation_id)) {
        if (persisted->target_key != key || persisted->action != request.action ||
            persisted->dispatch != request.dispatch) {
            return {failed(request, "OPERATION_ID_CONFLICT", "operation id was already used for a different target or action"),
                    {}};
        }
        return {persisted->response, {}};
    }

    std::shared_ptr<Inflight> entry;
    std::promise<Dispatch> promise;
    {
        std::lock_guard lock(mutex_);
        const auto found = inflight_.find(request.operation_id);
        if (found != inflight_.end()) {
            entry = found->second;
        } else {
            entry = std::make_shared<Inflight>(Inflight{key, request.action, request.dispatch, promise.get_future().share()});
            inflight_.emplace(request.operation_id, entry);
            entry.reset();
        }
    }
    if (entry) {
        if (entry->target_key != key || entry->action != request.action || entry->dispatch != request.dispatch) {
            return {failed(request, "OPERATION_ID_CONFLICT", "operation id is in use by a different target or action"), {}};
        }
        return entry->result.get();
    }

    try {
        promise.set_value(begin_dispatch(request, key));
    } catch (...) {
        promise.set_exception(std::current_exception());
    }
    std::shared_future<Dispatch> result;
    {
        std::lock_guard lock(mutex_);
        result = inflight_.at(request.operation_id)->result;
        inflight_.erase(request.operation_id);
    }
    changed_.notify_all();
    return result.get();
}

Dispatch Dispatcher::begin_dispatch(const Request& request, const std::string& key) {
    const Json accepted = accepted_response(request.operation_id, key);
    state_.record_accepted(request.operation_id, key, request.action, host_.now(), accepted, request.actor,
                           request.dispatch);
    if (is_deferred_excubitor(request) && request.dispatch == "prepare") return {accepted, {}};
    // An emergency is for a service that is stuck: it does not wait behind that service's build. Its own come one by one.
    const std::string lane = request.is_emergency() ? key + ":emergency" : key;
    return {operations_.run(lane, [&] { return execute_recorded(request); }), {}};
}

Dispatch Dispatcher::commit_deferred(const Request& request, const std::string& key) {
    if (!is_deferred_excubitor(request)) {
        return {failed(request, "COMMIT_NOT_SUPPORTED", "commit is supported only for Excubitor stop/restart"), {}};
    }
    const std::optional<OperationRecord> persisted = state_.get_operation(request.operation_id);
    if (!persisted) return {failed(request, "OPERATION_NOT_PREPARED", "operation was not prepared"), {}};
    if (persisted->target_key != key || persisted->action != request.action) {
        return {failed(request, "OPERATION_ID_CONFLICT", "prepared operation target/action does not match commit"), {}};
    }
    if (persisted->dispatch != "prepare") {
        return {failed(request, "OPERATION_NOT_PREPARED", "operation was not prepared"), {}};
    }
    if (persisted->response["state"] != "accepted") return {persisted->response, {}};

    Request commit = request;
    return {persisted->response, [this, commit, key] {
                {
                    // Several sockets can carry the same commit; only the first reply runs it.
                    std::lock_guard lock(mutex_);
                    if (closing_ || committed_deferred_.count(commit.operation_id) > 0) return;
                    committed_deferred_.insert(commit.operation_id);
                    running_deferred_ += 1;
                }
                try {
                    const std::optional<OperationRecord> current = state_.get_operation(commit.operation_id);
                    if (current && current->response["state"] == "accepted") {
                        operations_.run(key, [&] {
                            if (!closing()) execute_recorded(commit);
                        });
                    }
                } catch (...) {
                    host_.log_error(message_of(std::current_exception()));
                }
                {
                    std::lock_guard lock(mutex_);
                    committed_deferred_.erase(commit.operation_id);
                    running_deferred_ -= 1;
                }
                changed_.notify_all();
            }};
}

Json Dispatcher::execute_recorded(const Request& request) {
    Json response;
    try {
        response = execute(request);
    } catch (...) {
        response = failed(request, "OPERATION_FAILED", message_of(std::current_exception()));
    }
    try {
        state_.record_completed(request.operation_id, host_.now(), response);
    } catch (...) {
        host_.log_error("failed to persist completed local-control operation " + request.operation_id + ": " +
                        message_of(std::current_exception()));
        if (request.action=="daily-save") return failed(request,"AUDIT_UNCERTAIN","reload before retry");
    }
    return response;
}

Json Dispatcher::execute(const Request& request) {
    if (request.action=="daily-save") {
        if (closing() || !host_.owns_schedule || !host_.owns_schedule(request) || !host_.save_schedule)
            return failed(request,"OWNER_REQUIRED","supervised backend required");
        return host_.save_schedule(request);
    }
    if (request.is_service()) return host_.execute_service(request);
    if (request.action != "start" && request.action != "stop" && request.action != "restart" &&
        request.action != "status") {
        throw std::runtime_error("action " + request.action + " is invalid for Excubitor");
    }
    return completed_response(request.operation_id, host_.excubitor(request.action));
}

bool Dispatcher::drain_for(std::chrono::milliseconds timeout) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    {
        std::unique_lock lock(mutex_);
        if (!changed_.wait_until(lock, deadline, [this] { return inflight_.empty() && running_deferred_ == 0; })) {
            return false;
        }
    }
    const auto left = deadline - std::chrono::steady_clock::now();
    return operations_.drain_for(left.count() > 0 ? left : std::chrono::steady_clock::duration::zero());
}

} // namespace excubitor::supervisor
