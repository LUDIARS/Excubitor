// Domain: service-chain
#include "chain/service_executions.hpp"

#include "chain/capabilities.hpp"
#include "chain/service_contract.hpp"
#include "common/json_fields.hpp"
#include "common/local_redis.hpp"

#include <portus/cbor.hpp>

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace excubitor::chain {
namespace {

using portus::ChainError;
using portus::Json;

constexpr const char* kService = "excubitor";
/** The one service these operations are for. */
constexpr const char* kCaller = "concordia";
/** What Execute needs: `service.control` of the declaration, as Cernere writes it. */
constexpr const char* kScope = "service:control";
/** The version of the records in the ledger, which no one outside sees. */
constexpr std::uint16_t kRecordVersion = 1;

/** `retainMs` of the declaration, which is also what ServiceChains keeps the chain for. */
constexpr std::int64_t kRetainMs = portus::kChainDefaultRetainMs;

celeritas::Refusal frame_of(ServiceError error, const std::string& message = {}) {
    return {.code = static_cast<std::uint16_t>(error), .retryable = retryable(error), .message = message.empty() ? to_string(error) : message, .diagnostics = {}};
}

/** A refusal of ServiceChains in the words of Execute. The limits of the tree keep the chain's own number. */
celeritas::Refusal execute_refusal(ChainError error) {
    switch (error) {
    case ChainError::invalid_argument: return frame_of(ServiceError::invalid_argument);
    case ChainError::conflict: return frame_of(ServiceError::idem_conflict);
    case ChainError::gone: return frame_of(ServiceError::gone);
    case ChainError::busy: return frame_of(ServiceError::busy);
    case ChainError::limit_exceeded: return chain_refusal_frame(error);
    default: return frame_of(ServiceError::unavailable);
    }
}

void finish(const celeritas::Reply& reply, const Json& body) {
    auto encoded = portus::cbor_encode(body);
    if (!encoded.bytes) throw std::runtime_error("an answer that CBOR cannot carry");
    (void)reply.finish(std::move(*encoded.bytes));
}

bool reserved(const std::string& code) { return code == local_redis::code || code == "excubitor" || code == "excubitor-viewer-dmz"; }

const lapilli::Json* service_in(const lapilli::Json& catalog, const std::string& code) {
    const auto& services = fields::list(catalog, "services");
    const auto found = std::ranges::find_if(services, [&](const lapilli::Json& each) { return fields::text_or_empty(each, "code") == code; });
    return found == services.end() ? nullptr : &*found;
}

/** "service.restart" -> "restart", as the supervisor calls it. */
std::string action_of(const Json& pin) {
    const std::string& subject = pin.at("subject").as_string();
    return subject.substr(subject.find('.') + 1);
}

bool pin_holds(const Json& pin, const Json& answer) {
    return pin.at("service").as_string() == kService && pin.at("version") == answer.at("version") && pin.at("revision") == capabilities().at("revision")
        && pin.at("declRev").as_string() == capabilities_revision();
}

std::string person_of(const Json& origin) {
    const Json* entry = origin.find("entry");
    return std::string(kCaller) + ":" + origin.at("by").as_string() + ":" + (entry != nullptr ? *entry : origin.at("flow")).as_string();
}

} // namespace

std::vector<celeritas::Operation> ServiceExecutions::operations() {
    using Request = celeritas::Request;
    using Reply = celeritas::Reply;
    const auto number = [](auto error) { return static_cast<std::uint16_t>(error); };
    const celeritas::ContractErrors service{number(ServiceError::version_unsupported), number(ServiceError::unauthenticated), number(ServiceError::busy), number(ServiceError::unavailable)};
    const celeritas::ContractErrors chain{number(ChainError::version_unsupported), number(ChainError::unauthenticated), number(ChainError::busy), number(ChainError::unavailable)};
    const auto service_operation = [&](std::uint16_t operation, std::function<void(Request&&, Reply)> handle) {
        return celeritas::Operation{.number = operation, .contract_versions = {kServiceContractVersion}, .errors = service, .handle = std::move(handle)};
    };
    const auto chain_operation = [&](std::uint16_t operation, std::function<void(Request&&, Reply)> handle) {
        return celeritas::Operation{.number = operation, .contract_versions = {portus::kChainContractVersion}, .errors = chain, .handle = std::move(handle)};
    };
    const auto look = [this](Request&& request, const Reply& reply) { look_up(request, reply); };
    return {service_operation(kDescribe, [this](Request&& request, const Reply& reply) { describe(request, reply); }),
            service_operation(kExecute, [this](Request&& request, const Reply& reply) { execute(request, reply); }),
            service_operation(kGetStatus, look),
            service_operation(kGetResult, look),
            service_operation(kCancel, look),
            chain_operation(portus::kReadChainOperation, [this](Request&& request, const Reply& reply) { read_chain(request, reply); }),
            chain_operation(portus::kCancelChainOperation, [this](Request&& request, const Reply& reply) { cancel_chain(request, reply); })};
}

void ServiceExecutions::dress(ExecutionStore& store, ChainLedger& ledger, std::int64_t now_ms, const portus::ChainKey& key, portus::ChainEnvelope& envelope, const portus::ChainUnit* root) {
    const auto execution = store.of_chain(key);
    if (!execution) throw std::runtime_error("the chain is not an Execute");
    if (root == nullptr) throw std::runtime_error("the chain's own row is not known");
    Json data = Json::object({{"snapshot", snapshot_of(*execution, *root, now_ms)}});
    if (envelope.state != portus::ChainState::pending) {
        // Saved before it is sent, and an end does not change any more. The rows of this envelope may be only the last ones.
        const auto saved = ledger.find(key);
        if (!saved || !saved->finished_at_ms) throw std::runtime_error("the end of the chain is not saved");
        data.set("result", result_of(*execution, saved->envelope));
    }
    envelope.data = std::move(data);
}

void ServiceExecutions::describe(const celeritas::Request& request, const celeritas::Reply& reply) const {
    const auto wanted = parse_describe(request.params);
    if (!wanted.value) return (void)reply.refuse(frame_of(ServiceError::invalid_argument, wanted.problem));
    if (request.caller.service != kCaller) return (void)reply.refuse(frame_of(ServiceError::forbidden));
    if (wanted.value->service != kService) return (void)reply.refuse(frame_of(ServiceError::not_found));
    if (wanted.value->wanted_revision.value_or(capabilities_revision()) != capabilities_revision()) return (void)reply.refuse(frame_of(ServiceError::version_unsupported));
    finish(reply, Json::object({{"data", Json::object({{"catalog", capabilities()}, {"declRev", capabilities_revision()}})}}));
}

std::optional<ServiceError> ServiceExecutions::refusal(const ExecuteRequest& request, bool conflicts) const {
    const Json& pin = request.target.pin;
    const Json* answer = capability(pin.at("subject").as_string());
    if (answer == nullptr || !pin_holds(pin, *answer)) return ServiceError::pin_mismatch;
    const auto now = deps_.now_ms();
    if (request.accept_by_ms < now || request.deadline_ms <= now) return ServiceError::expired;
    if (conflicts) return ServiceError::idem_conflict;
    // Each try is a new `idem` here (`maxAttempts` 1).
    if (request.target.attempt > 1) return ServiceError::precondition_failed;
    const auto catalog = deps_.catalog();
    const auto* service = service_in(*catalog, request.args.at("code").as_string());
    if (service == nullptr || (fields::is_true(*service, "disabled") && action_of(pin) != "stop")) return ServiceError::precondition_failed;
    return std::nullopt;
}

ServiceChains::Run ServiceExecutions::run(const Execution& execution, const Json& args, const Json* runtime) const {
    ServiceAction action;
    action.code = args.at("code").as_string();
    action.action = action_of(execution.pin);
    action.built = args.at("build").as_string() == "never";
    action.actor = person_of(execution.origin);
    if (runtime) action.runtime = {{"run",execution.origin.at("run").as_string()},
        {"step",execution.origin.at("step").as_string()},{"env",lapilli::json::parse(runtime->dump())}};
    const lapilli::Json line{{"execution", execution.id},
                             {"kick", execution.kick},
                             {"run", execution.origin.at("run").as_string()},
                             {"step", execution.origin.at("step").as_string()},
                             {"actor", action.actor},
                             {"action", action.action},
                             {"code", action.code}};
    return [log = deps_.log, line, begin = deps_.lifecycle->run(std::move(action))](const portus::ChainKey& key) {
        log(30, "chain: an operation of Concordia's begins", line);
        begin(key);
    };
}

void ServiceExecutions::execute(const celeritas::Request& request, const celeritas::Reply& reply) {
    const auto refuse = [&reply](ServiceError error, const std::string& message = {}) { (void)reply.refuse(frame_of(error, message)); };
    const auto read = parse_execute(request.params);
    if (!read.value) return refuse(ServiceError::invalid_argument, read.problem);
    const ExecuteRequest& wanted = *read.value;
    if (input_hash_of(request.caller.service, wanted) != wanted.input_hash) return refuse(ServiceError::invalid_argument, "inputHash is not that of the request");
    // A function this service does not have is a matter of the pin.
    const Json* answer = capability(wanted.target.pin.at("subject").as_string());
    if (answer != nullptr && !args_allowed(*answer, wanted.args)) return refuse(ServiceError::invalid_argument, "args is not what the function needs");
    if (request.caller.service != kCaller || !deps_.has_scope(kCaller, kScope) || reserved(wanted.args.at("code").as_string())) return refuse(ServiceError::forbidden);
    const auto* runtime = request.params.find("runtimeEnv");
    if (runtime && (action_of(wanted.target.pin) == "stop" || !deps_.has_scope(kCaller, "service:inject")))
        return refuse(ServiceError::forbidden);
    if (!deps_.chains->available()) return refuse(ServiceError::unavailable);

    Execution execution;
    execution.key = {request.caller.service, wanted.scope.chain, wanted.scope.call};
    execution.tenant = wanted.scope.tenant;
    execution.project = wanted.scope.project;
    execution.kick = wanted.target.kick;
    execution.idem = wanted.idem;
    execution.attempt = wanted.target.attempt;
    execution.pin = wanted.target.pin;
    execution.digest = portus::chain_request_digest(kExecute, kServiceContractVersion, request.params, {"acceptBy", "deadline", "waitMs", "runtimeEnv"});
    execution.origin = wanted.origin;
    execution.accepted_at_ms = deps_.now_ms();

    std::lock_guard lock(executing_);
    const auto there = deps_.store->like(execution);
    const bool same = there.size() == 1 && there.front().key == execution.key && there.front().digest == execution.digest;
    // Its row may be there without the chain: the process ended between the two, so nothing began and nobody was answered.
    const bool taken = same && (deps_.chains->known(execution.key) || deps_.ledger->find(execution.key));
    if (!taken) {
        if (const auto error = refusal(wanted, !there.empty() && !same)) return refuse(*error);
    }
    if (same) {
        execution = there.front();
    } else {
        execution.id = "ex-" + deps_.new_id();
        deps_.store->insert(execution);
    }
    const auto operation = service_operation_of(action_of(execution.pin));
    portus::ChainContext context;
    context.chain = wanted.scope.chain;
    context.call = wanted.scope.call;
    context.unit_limit = wanted.scope.unit_limit;
    context.wait_ms = (std::min)(wanted.wait_ms, portus::kChainDefaultWaitMs);
    context.deadline_ms = wanted.deadline_ms;
    deps_.carriage->ask(execution.key, reply, std::nullopt, [&](const portus::ChainDestination& to) -> std::optional<celeritas::Refusal> {
        const auto admission = deps_.chains->accept({execution.key.service, ""}, operation, kRecordVersion, context, execution.digest, to, run(execution, wanted.args, runtime));
        if (admission.kind != portus::ChainAdmission::Kind::refused) return std::nullopt;
        // Nothing was taken, so the same names may come again.
        if (!taken) deps_.store->erase(execution.key);
        return execute_refusal(admission.error);
    });
}

void ServiceExecutions::look_up(const celeritas::Request& request, const celeritas::Reply& reply) const {
    const auto refuse = [&reply](ServiceError error, const std::string& message = {}) { (void)reply.refuse(frame_of(error, message)); };
    const auto read = parse_execution_query(request.operation, request.params);
    if (!read.value) return refuse(ServiceError::invalid_argument, read.problem);
    const ExecutionQuery& wanted = *read.value;
    if (request.caller.service != kCaller) return refuse(ServiceError::forbidden);
    if (!deps_.chains->available()) return refuse(ServiceError::unavailable);
    const auto execution = deps_.store->of_kick(request.caller.service, wanted.scope.tenant, wanted.scope.project, wanted.target.kick);
    const auto saved = execution ? deps_.ledger->find(execution->key) : std::nullopt;
    const auto* root = saved ? root_of(saved->envelope) : nullptr;
    if (root == nullptr || execution->attempt != wanted.target.attempt || wanted.execution.value_or(execution->id) != execution->id) return refuse(ServiceError::not_found);
    // CBOR puts the keys in one order, so this compares the values.
    if (cbor_sha256(execution->pin) != cbor_sha256(wanted.target.pin)) return refuse(ServiceError::pin_mismatch);
    const auto now = deps_.now_ms();
    if (saved->finished_at_ms && *saved->finished_at_ms + kRetainMs <= now) return refuse(ServiceError::gone);

    const bool ended = portus::is_terminal(root->status);
    Json data = Json::object({{"snapshot", snapshot_of(*execution, *root, now)}});
    if (request.operation == kCancel) {
        // Stopping a build half-way leaves its products half made.
        if (!ended) return refuse(ServiceError::cancel_unsupported);
        data.set("disposition", "already-terminal");
        return finish(reply, Json::object({{"data", data}}));
    }
    if (request.operation == kGetStatus && root->seq < wanted.min_seq) return refuse(ServiceError::not_ready);
    if (request.operation == kGetResult) {
        if (!ended) return refuse(ServiceError::not_ready);
        const Json result = result_of(*execution, saved->envelope);
        if (wanted.result_id.value_or(result.at("id").as_string()) != result.at("id").as_string()) return refuse(ServiceError::precondition_failed);
        data.set("result", result);
    }
    data.set("chain", execution->key.chain);
    data.set("call", execution->key.call);
    finish(reply, Json::object({{"data", data}}));
}

void ServiceExecutions::read_chain(const celeritas::Request& request, const celeritas::Reply& reply) const {
    const auto refuse = [&reply](ChainError error) { (void)reply.refuse(chain_refusal_frame(error)); };
    const auto wanted = portus::parse_read_chain(request.params);
    if (!wanted.value) return refuse(ChainError::invalid_argument);
    if (!deps_.chains->available()) return refuse(ChainError::unavailable);
    const portus::ChainKey key{request.caller.service, wanted.value->chain, wanted.value->call};
    // Read first: a later change of this row is newer than what the caller has seen, and comes with the answer.
    const auto saved = deps_.ledger->find(key);
    const auto* root = saved ? root_of(saved->envelope) : nullptr;
    deps_.carriage->ask(key, reply, root != nullptr ? std::optional(*root) : std::nullopt, [&](const portus::ChainDestination& to) -> std::optional<celeritas::Refusal> {
        const auto error = deps_.chains->read({key.service, ""}, *wanted.value, to);
        return error ? std::optional(chain_refusal_frame(*error)) : std::nullopt;
    });
}

void ServiceExecutions::cancel_chain(const celeritas::Request& request, const celeritas::Reply& reply) const {
    const auto refuse = [&reply](ChainError error) { (void)reply.refuse(chain_refusal_frame(error)); };
    const auto wanted = portus::parse_cancel_chain(request.params);
    if (!wanted.value) return refuse(ChainError::invalid_argument);
    const auto error = deps_.chains->cancel({request.caller.service, ""}, *wanted.value, [reply](const portus::CancelChainReply& answer) { finish(reply, portus::to_json(answer)); });
    if (error) refuse(*error);
}

} // namespace excubitor::chain
