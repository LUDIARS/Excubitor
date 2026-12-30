// Domain: service-chain
#include "chain/service_contract.hpp"

#include "chain/capabilities.hpp"
#include "common/iso_datetime.hpp"

#include <portus/util.hpp>

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <regex>
#include <string_view>

namespace excubitor::chain {
namespace {

using portus::Json;

constexpr std::int64_t kLargestInteger = (std::int64_t{1} << 53) - 1;
constexpr int kMostAttempts = 8;

bool matches(const std::string& text, const std::regex& pattern) { return text.size() <= 256 && std::regex_match(text, pattern); }

bool hash_valid(std::string_view text) {
    return text.size() == 64 && std::ranges::all_of(text, [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

bool subject_valid(std::string_view text) {
    static const std::regex kPattern(R"(^[a-z][a-z0-9-]{0,47}(\.[a-z][a-z0-9-]{0,47}){1,3}$)");
    return matches(std::string(text), kPattern);
}

bool version_valid(std::string_view text) {
    static const std::regex kPattern(R"(^([1-9]\d{0,4})\.(0|[1-9]\d{0,4})\.(0|[1-9]\d{0,4})$)");
    std::smatch part;
    const std::string copy(text);
    if (copy.size() > 32 || !std::regex_match(copy, part, kPattern)) return false;
    return std::ranges::all_of(std::initializer_list<int>{1, 2, 3}, [&](int i) { return part[static_cast<std::size_t>(i)].str().size() < 5 || part[static_cast<std::size_t>(i)].str() <= "65535"; });
}

/** One map: reads what it must have, and refuses what it may not. The first problem of the request stays. */
class Fields {
public:
    Fields(const Json& json, std::string path, std::initializer_list<std::string_view> known, std::string& problem) : json_(json), path_(std::move(path)), problem_(problem) {
        if (!json.is_object()) wrong("", "is not a map");
        for (const auto& [key, value] : json.members()) {
            // The key is the caller's text, so it is not repeated.
            if (!std::ranges::contains(known, std::string_view(key))) wrong("", "has an unknown key");
        }
    }

    [[nodiscard]] const Json* optional(std::string_view key) const { return json_.find(key); }
    const Json& any(std::string_view key) {
        const Json* value = json_.find(key);
        if (value == nullptr) wrong(key, "is missing");
        return json_.at(key);
    }
    const Json& map(std::string_view key) {
        const Json& value = any(key);
        if (!value.is_object()) wrong(key, "is not a map");
        return value;
    }
    std::string text(std::string_view key, bool (*valid)(std::string_view)) {
        const Json& value = any(key);
        if (!value.is_string() || !valid(value.as_string())) wrong(key, "has the wrong form");
        return value.as_string();
    }
    std::optional<std::string> optional_text(std::string_view key, bool (*valid)(std::string_view)) {
        return optional(key) == nullptr ? std::nullopt : std::optional(text(key, valid));
    }
    std::int64_t integer(std::string_view key, std::int64_t least, std::int64_t most) {
        const double value = any(key).as_number(-1);
        if (!any(key).is_number() || std::trunc(value) != value || value < static_cast<double>(least) || value > static_cast<double>(most)) {
            wrong(key, "is not an integer in the range");
            return least;
        }
        return static_cast<std::int64_t>(value);
    }
    std::int64_t time(std::string_view key) {
        const std::string& value = any(key).as_string();
        const auto at = parse_iso_datetime(value);
        // Exactly the one form with milliseconds.
        if (!at || portus::iso_time(*at) != value) wrong(key, "is not a time");
        return at.value_or(0);
    }
    void wrong(std::string_view key, const char* reason) {
        if (problem_.empty()) problem_ = path_ + (key.empty() ? "" : ".") + std::string(key) + " " + reason;
    }

private:
    const Json& json_;
    std::string path_;
    std::string& problem_;
};

ServiceScope read_scope(const Json& json, std::string& problem) {
    Fields fields(json, "ctx", {"tenant", "project", "chain", "call", "unitLimit"}, problem);
    ServiceScope out;
    out.tenant = fields.text("tenant", portus::chain_id_valid);
    out.project = fields.text("project", portus::chain_id_valid);
    out.chain = fields.text("chain", portus::chain_id_valid);
    out.call = fields.text("call", portus::chain_unit_valid);
    out.unit_limit = static_cast<std::size_t>(fields.integer("unitLimit", 1, static_cast<std::int64_t>(portus::kChainMaxUnits)));
    return out;
}

ServiceTarget read_target(const Json& json, std::string& problem) {
    Fields fields(json, "target", {"pin", "kick", "attempt"}, problem);
    ServiceTarget out;
    out.pin = fields.map("pin");
    out.kick = fields.text("kick", portus::chain_id_valid);
    out.attempt = static_cast<int>(fields.integer("attempt", 1, kMostAttempts));
    Fields pin(out.pin, "target.pin", {"service", "subject", "version", "revision", "declRev", "contractVersion"}, problem);
    (void)pin.text("service", portus::chain_id_valid);
    (void)pin.text("subject", subject_valid);
    (void)pin.text("version", version_valid);
    (void)pin.integer("revision", 1, kLargestInteger);
    (void)pin.text("declRev", hash_valid);
    if (pin.integer("contractVersion", 1, 65535) != kServiceContractVersion) pin.wrong("contractVersion", "is not the frame's");
    return out;
}

void check_origin(const Json& origin, std::string& problem) {
    const std::string& by = origin.at("by").as_string();
    const bool flow = by == "flow" || by == "session";
    Fields fields = flow ? Fields(origin, "origin", {"by", "root", "parent", "run", "step", "flow", "flowRev"}, problem) : Fields(origin, "origin", {"by", "root", "parent", "run", "step", "entry"}, problem);
    if (!flow && by != "person" && by != "service") fields.wrong("by", "has the wrong form");
    const auto root = fields.text("root", portus::chain_id_valid);
    const auto parent = fields.optional_text("parent", portus::chain_id_valid);
    const auto run = fields.text("run", portus::chain_id_valid);
    (void)fields.text("step", portus::chain_id_valid);
    if (flow) {
        (void)fields.text("flow", portus::chain_name_valid);
        (void)fields.integer("flowRev", 1, kLargestInteger);
        return;
    }
    (void)fields.text("entry", portus::chain_name_valid);
    if (!parent && root != run) fields.wrong("root", "is not the run");
}

template <typename Request>
portus::ChainParsed<Request> parsed(Request request, std::string problem) {
    if (!problem.empty()) return {std::nullopt, std::move(problem)};
    return {std::move(request), {}};
}

/** A declared failure, null for a kind the entry does not name. */
const Json* declared_failure(const Json* answer, const std::string& kind) {
    if (answer == nullptr) return nullptr;
    const auto& errors = answer->at("errors").items();
    const auto found = std::ranges::find_if(errors, [&](const Json& each) { return each.at("name").as_string() == kind; });
    return found == errors.end() ? nullptr : &*found;
}

Json error_of(const portus::ChainEnvelope& ended, const portus::ChainUnit& root, const Json* answer) {
    // The unit that failed has the reason; the root's says only that one of its units did.
    auto rows = ended.trace;
    std::ranges::sort(rows, [](const auto& a, const auto& b) { return portus::chain_unit_before(a.unit, b.unit); });
    const auto failed = std::ranges::find_if(rows, [&](const auto& row) { return row.unit != root.unit && row.status == portus::UnitStatus::failed && row.error; });
    auto problem = failed != rows.end() ? *failed->error : root.error.value_or(portus::ChainProblem{});
    const Json* declared = declared_failure(answer, problem.kind);
    // The caller refuses a kind it was not told of.
    if (declared == nullptr && problem.kind != "interrupted") problem.kind = "supervisor-failed";
    Json out = Json::object({{"kind", problem.kind}, {"retryable", problem.retryable && declared != nullptr && declared->at("retryable").as_bool() && root.effect == portus::UnitEffect::none}});
    if (problem.retry_after_ms) out.set("retryAfterMs", *problem.retry_after_ms);
    return out;
}

const char* outcome_of(const std::string& subject, bool changed) {
    if (subject == "service.restart") return "restarted";
    if (!changed) return "unchanged";
    return subject == "service.stop" ? "stopped" : "started";
}

/** What the outcome declares to give, from the root's `data`; what has no value is left out. */
Json refs_of(const Json* answer, const std::string& outcome, const Json& data) {
    Json out = Json::object();
    if (answer == nullptr) return out;
    for (const Json& each : answer->at("outcomes").items()) {
        if (each.at("name").as_string() != outcome) continue;
        for (const auto& [name, need] : each.at("gives").members()) {
            const Json& value = data.at(name == "git-hash" ? "gitHash" : name);
            if (!value.is_null()) out.set(name, value);
        }
    }
    return out;
}

portus::UnitEffect effect_of(const portus::ChainUnit& root) {
    if (root.status == portus::UnitStatus::accepted) return portus::UnitEffect::none;
    // Under way: what is done so far is in the units, what is being done no one can say.
    return portus::is_terminal(root.status) ? root.effect.value_or(portus::UnitEffect::unknown) : portus::UnitEffect::unknown;
}

} // namespace

const char* to_string(ServiceError error) {
    switch (error) {
    case ServiceError::version_unsupported: return "VERSION_UNSUPPORTED";
    case ServiceError::unauthenticated: return "UNAUTHENTICATED";
    case ServiceError::invalid_argument: return "INVALID_ARGUMENT";
    case ServiceError::forbidden: return "FORBIDDEN";
    case ServiceError::pin_mismatch: return "PIN_MISMATCH";
    case ServiceError::expired: return "EXPIRED";
    case ServiceError::idem_conflict: return "IDEM_CONFLICT";
    case ServiceError::not_found: return "NOT_FOUND";
    case ServiceError::gone: return "GONE";
    case ServiceError::cancel_unsupported: return "CANCEL_UNSUPPORTED";
    case ServiceError::precondition_failed: return "PRECONDITION_FAILED";
    case ServiceError::not_ready: return "NOT_READY";
    case ServiceError::busy: return "BUSY";
    case ServiceError::unavailable: return "UNAVAILABLE";
    }
    return "UNAVAILABLE";
}

bool retryable(ServiceError error) { return error == ServiceError::not_ready || error == ServiceError::busy || error == ServiceError::unavailable; }

portus::ChainParsed<DescribeRequest> parse_describe(const Json& params) {
    std::string problem;
    Fields fields(params, "$", {"ctx", "service", "wantedRev"}, problem);
    (void)read_scope(fields.map("ctx"), problem);
    DescribeRequest out;
    out.service = fields.text("service", portus::chain_id_valid);
    out.wanted_revision = fields.optional_text("wantedRev", hash_valid);
    return parsed(std::move(out), std::move(problem));
}

portus::ChainParsed<ExecuteRequest> parse_execute(const Json& params) {
    std::string problem;
    Fields fields(params, "$", {"ctx", "target", "origin", "idem", "inputHash", "args", "acceptBy", "deadline", "waitMs", "approvalId", "previousKick", "runtimeEnv"}, problem);
    ExecuteRequest out;
    out.scope = read_scope(fields.map("ctx"), problem);
    out.target = read_target(fields.map("target"), problem);
    out.origin = fields.map("origin");
    check_origin(out.origin, problem);
    out.idem = fields.text("idem", portus::chain_id_valid);
    out.input_hash = fields.text("inputHash", hash_valid);
    out.args = fields.map("args");
    if (fields.optional("runtimeEnv")) {
        const auto& env = fields.map("runtimeEnv");
        if (env.members().empty() || env.members().size()>64 || env.dump().size()>32768)
            fields.wrong("runtimeEnv", "has invalid size");
        for (const auto& [name, value] : env.members())
            if (!value.is_string() || name.empty() || name.size()>128 || value.as_string().find('\0')!=std::string::npos)
                fields.wrong("runtimeEnv", "contains invalid data");
    }
    out.accept_by_ms = fields.time("acceptBy");
    out.deadline_ms = fields.time("deadline");
    out.wait_ms = fields.integer("waitMs", 1, portus::kChainMaxMs);
    (void)fields.optional_text("approvalId", portus::chain_id_valid);
    const auto previous = fields.optional_text("previousKick", portus::chain_id_valid);
    if (out.accept_by_ms > out.deadline_ms) fields.wrong("acceptBy", "is after the deadline");
    if (previous == out.target.kick) fields.wrong("previousKick", "is the kick itself");
    if (out.target.attempt > 1 && !previous) fields.wrong("previousKick", "is missing");
    return parsed(std::move(out), std::move(problem));
}

portus::ChainParsed<ExecutionQuery> parse_execution_query(std::uint16_t operation, const Json& params) {
    std::string problem;
    ExecutionQuery out;
    const auto read = [&](Fields fields) {
        out.scope = read_scope(fields.map("ctx"), problem);
        out.target = read_target(fields.map("target"), problem);
        return fields;
    };
    if (operation == kGetStatus) {
        auto fields = read({params, "$", {"ctx", "target", "execution", "minSeq"}, problem});
        out.execution = fields.optional_text("execution", portus::chain_id_valid);
        if (fields.optional("minSeq") != nullptr) out.min_seq = static_cast<std::uint64_t>(fields.integer("minSeq", 0, kLargestInteger));
    } else if (operation == kGetResult) {
        auto fields = read({params, "$", {"ctx", "target", "execution", "resultId"}, problem});
        out.execution = fields.optional_text("execution", portus::chain_id_valid);
        out.result_id = fields.optional_text("resultId", portus::chain_id_valid);
    } else {
        auto fields = read({params, "$", {"ctx", "target", "execution", "cancelId", "expectedSeq", "validUntil", "reason", "approvalId"}, problem});
        out.execution = fields.text("execution", portus::chain_id_valid);
        // Nothing here can be cancelled, so these only have to be right.
        (void)fields.text("cancelId", portus::chain_id_valid);
        (void)fields.integer("expectedSeq", 1, kLargestInteger);
        (void)fields.time("validUntil");
        (void)fields.text("reason", portus::chain_name_valid);
        (void)fields.optional_text("approvalId", portus::chain_id_valid);
    }
    return parsed(std::move(out), std::move(problem));
}

std::string input_hash_of(const std::string& requester, const ExecuteRequest& request) {
    return cbor_sha256(Json::object({{"tenant", request.scope.tenant},
                                     {"project", request.scope.project},
                                     {"requester", requester},
                                     {"subject", "service"},
                                     {"run", request.origin.at("run")},
                                     {"step", request.origin.at("step")},
                                     {"pin", request.target.pin},
                                     {"args", request.args}}));
}

const portus::ChainUnit* root_of(const portus::ChainEnvelope& envelope) {
    const auto found = std::ranges::find(envelope.trace, envelope.call, &portus::ChainUnit::unit);
    return found == envelope.trace.end() ? nullptr : &*found;
}

Json snapshot_of(const Execution& execution, const portus::ChainUnit& root, std::int64_t now_ms) {
    Json out = Json::object({{"execution", execution.id},
                             {"status", portus::to_string(root.status)},
                             {"seq", root.seq},
                             {"observedAt", portus::iso_time(now_ms)},
                             {"effect", portus::to_string(effect_of(root))},
                             {"cancelPending", false}});
    if (portus::is_terminal(root.status)) out.set("resultId", execution.id + ".result");
    return out;
}

Json result_of(const Execution& execution, const portus::ChainEnvelope& ended) {
    const portus::ChainUnit none;
    const portus::ChainUnit* row = root_of(ended);
    const portus::ChainUnit& root = row != nullptr ? *row : none;
    const std::string subject = execution.pin.at("subject").as_string();
    const Json* answer = capability(subject);
    const auto finished = root.finished_at_ms.value_or(execution.accepted_at_ms);
    Json out = Json::object({{"id", execution.id + ".result"},
                             {"origin", Json::object({{"by", "kick"}, {"kick", execution.kick}})},
                             {"attempt", execution.attempt},
                             {"status", portus::to_string(root.status)},
                             // One that ended before it began counts from when it was taken.
                             {"startedAt", portus::iso_time(root.started_at_ms.value_or((std::min)(execution.accepted_at_ms, finished)))},
                             {"finishedAt", portus::iso_time(finished)},
                             {"effect", portus::to_string(effect_of(root))}});
    if (root.status == portus::UnitStatus::succeeded) {
        const Json& data = ended.data ? *ended.data : root.result.value_or(Json());
        const std::string outcome = outcome_of(subject, data.at("changed").as_bool());
        out.set("outcome", outcome);
        out.set("refs", refs_of(answer, outcome, data));
        out.set("entities", Json::array());
    } else if (root.status == portus::UnitStatus::failed) {
        out.set("error", error_of(ended, root, answer));
    }
    return out;
}

} // namespace excubitor::chain
