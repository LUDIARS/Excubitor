// Domain: local-control
#include "supervisor/unit_operations.hpp"

#include "supervisor/response.hpp"

#include <exception>
#include <thread>
#include <utility>

namespace excubitor::supervisor {

Json interrupted_response(const UnitRecord& record) {
    const std::string code = record.target_key.substr(record.target_key.find(':') + 1);
    const Json value{{"code", code}, {"action", record.action}, {"changed", false}, {"running", nullptr}, {"pid", nullptr}, {"git_hash", nullptr}, {"health", nullptr}, {"units", record.units}};
    return failed_response(record.operation_id, "INTERRUPTED", "supervisor restarted before the operation completed", Json{{"kind", "service-operation"}, {"value", value}});
}

Json UnitOperations::run(const Request& request, TargetQueue& queue, const TellUnits& tell) {
    UnitRecord wanted{request.operation_id, request.target_key(), request.action, request.built() ? "never" : "auto", request.actor, deps_.now_ms(), Json::array(), nullptr};
    const auto refuse = [&](const char* code, const std::string& message) { return failed_response(request.operation_id, code, message); };
    const auto conflict = [&] { return refuse("OPERATION_ID_CONFLICT", "operation id was already used for a different target or action"); };
    const auto listen = [&](Running& running) { running.units.follow([&](const Json& units) { return !tell || tell(units); }); };
    const auto checkout = deps_.checkout ? deps_.checkout(request.code) : std::nullopt;

    std::shared_ptr<Running> running;
    std::unique_ptr<TargetQueue::Turn> service_turn;
    std::unique_ptr<TargetQueue::Turn> checkout_turn;
    std::promise<Json> promise;
    bool joined = false;
    {
        std::lock_guard lock(mutex_);
        if (const auto found = running_.find(request.operation_id); found != running_.end()) {
            running = found->second;
            joined = true;
        } else if (const auto kept = deps_.store->get(request.operation_id)) {
            return kept->same_request(wanted) ? kept->response : conflict();
        } else {
            service_turn = queue.try_turn(wanted.target_key);
            if (service_turn && checkout) checkout_turn = queue.try_turn("checkout:" + *checkout);
            if (!service_turn || (checkout && !checkout_turn)) {
                return refuse("SERVICE_BUSY", "an operation on service " + request.code + (service_turn ? "'s checkout" : "") + " is under way");
            }
            // Nothing has happened yet: a record that cannot be written refuses the request.
            deps_.store->accept(wanted);
            running = std::make_shared<Running>(wanted, deps_.now_ms, [this, id = request.operation_id, &running] {
                keep(id, [&] { deps_.store->set_units(id, running->units.json()); });
            });
            running->answer = promise.get_future().share();
            running_.emplace(request.operation_id, running);
        }
    }
    if (joined) {
        if (!running->record.same_request(wanted)) return conflict();
        listen(*running);
        return running->answer.get();
    }

    std::thread worker([&] {
        Json answer = work(request, running->units);
        keep(request.operation_id, [&] { deps_.store->complete(request.operation_id, running->units.json(), answer); });
        checkout_turn.reset();
        service_turn.reset();
        {
            std::lock_guard lock(mutex_);
            running_.erase(request.operation_id);
        }
        promise.set_value(std::move(answer));
        running->units.end();
    });
    listen(*running);
    worker.join();
    return running->answer.get();
}

Json UnitOperations::work(const Request& request, UnitLog& units) {
    try {
        return deps_.execute(request, units);
    } catch (const std::exception& error) {
        return failed_response(request.operation_id, "OPERATION_FAILED", error.what());
    }
}

void UnitOperations::keep(const std::string& operation_id, const std::function<void()>& write) const {
    try {
        write();
    } catch (const std::exception& error) {
        // The work is real: it goes on, and the record in memory has it.
        deps_.log_error("could not save operation " + operation_id + ": " + error.what());
    }
}

} // namespace excubitor::supervisor
