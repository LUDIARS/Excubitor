// Domain: local-control
#include "supervisor/state_store.hpp"

#include "lapilli/fs.hpp"
#include "local_control/protocol.hpp"
#include "supervisor/response.hpp"

#include <array>
#include <cmath>
#include <string_view>

namespace excubitor::supervisor {
namespace {

constexpr std::size_t kMaxStateBytes = 64u << 20;
constexpr std::array<std::string_view, 7> kActions = {"daily-save", "start",  "stop",      "restart",
                                                      "status", "kill-port", "claude-port-fix"};
constexpr std::array<std::string_view, 3> kDispatchModes = {"execute", "prepare", "commit"};

[[noreturn]] void invalid(const std::string& where) {
    throw StateFileError("local-control state is invalid: " + where);
}

void require_keys(const Json& object, std::initializer_list<std::string_view> known, const std::string& where) {
    if (!object.is_object()) invalid(where + " is not an object");
    for (const auto& [key, value] : object.items()) {
        (void)value;
        bool found = false;
        for (std::string_view name : known) found = found || key == name;
        if (!found) invalid(where + " has the unknown key " + key);
    }
}

std::string string_at(const Json& object, const char* key, const std::string& where) {
    const auto found = object.find(key);
    if (found == object.end() || !found->is_string()) invalid(where + "." + key + " is not a string");
    return found->get<std::string>();
}

template <std::size_t N>
std::string enum_at(const Json& object, const char* key, const std::array<std::string_view, N>& options,
                    std::optional<std::string_view> fallback, const std::string& where) {
    const auto found = object.find(key);
    if (found == object.end() && fallback) return std::string(*fallback);
    if (found == object.end() || !found->is_string()) invalid(where + "." + key + " is missing");
    const std::string value = found->get<std::string>();
    for (std::string_view option : options) {
        if (value == option) return value;
    }
    invalid(where + "." + key + " is not a known value");
}

/** LocalControlResponseSchema output (defaults filled in), or StateFileError. */
Json canonical(const Json& response, const std::string& where) {
    try {
        return local_control::canonical_response(response);
    } catch (const std::exception& error) {
        invalid(where + ": " + error.what());
    }
}

Json canonical_excubitor_status(const Json& status) {
    Json wrapper = Json::object();
    wrapper["protocol_version"] = 1;
    wrapper["operation_id"] = "state";
    wrapper["ok"] = true;
    wrapper["state"] = "completed";
    wrapper["payload"] = status;
    Json payload = canonical(wrapper, "excubitor")["payload"];
    if (payload.value("kind", "") != "excubitor-status") invalid("excubitor is not an Excubitor status");
    return payload;
}

Json parse_operation(const Json& record, const std::string& where) {
    require_keys(record,
                 {"operation_id", "target_key", "action", "actor", "dispatch", "accepted_at", "completed_at", "response"},
                 where);
    Json out = Json::object();
    out["operation_id"] = string_at(record, "operation_id", where);
    out["target_key"] = string_at(record, "target_key", where);
    out["action"] = enum_at(record, "action", kActions, std::nullopt, where);
    out["actor"] = record.contains("actor") ? Json(string_at(record, "actor", where)) : Json("unknown");
    out["dispatch"] = enum_at(record, "dispatch", kDispatchModes, std::string_view("execute"), where);
    out["accepted_at"] = string_at(record, "accepted_at", where);
    if (record.contains("completed_at")) out["completed_at"] = string_at(record, "completed_at", where);
    if (!record.contains("response")) invalid(where + ".response is missing");
    out["response"] = canonical(record["response"], where + ".response");
    return out;
}

OperationRecord to_record(const Json& record) {
    return {record["operation_id"].get<std::string>(), record["target_key"].get<std::string>(),
            record["action"].get<std::string>(),       record["actor"].get<std::string>(),
            record["dispatch"].get<std::string>(),     record["response"]};
}

Json* find_operation(Json& state, const std::string& operation_id) {
    for (Json& record : state["operations"]) {
        if (record["operation_id"] == operation_id) return &record;
    }
    return nullptr;
}

void keep_last(Json& operations, std::size_t max) {
    if (operations.size() <= max) return;
    Json kept = Json::array();
    for (std::size_t i = operations.size() - max; i < operations.size(); ++i) kept.push_back(std::move(operations[i]));
    operations = std::move(kept);
}

} // namespace

Json parse_persisted_state(std::string_view text) {
    std::string why;
    const std::optional<Json> parsed = lapilli::json::try_parse(text, {}, &why);
    if (!parsed) invalid("not JSON (" + why + ")");
    const Json& value = *parsed;
    require_keys(value, {"version", "supervisor", "excubitor", "operations"}, "state");
    const auto version = value.find("version");
    if (version == value.end() || !version->is_number() || version->get<double>() != 1) invalid("version is not 1");
    const auto supervisor = value.find("supervisor");
    if (supervisor == value.end()) invalid("supervisor is missing");
    require_keys(*supervisor, {"pid", "started_at"}, "supervisor");
    const auto pid = supervisor->find("pid");
    if (pid == supervisor->end() || !pid->is_number() || pid->get<double>() <= 0 ||
        std::floor(pid->get<double>()) != pid->get<double>()) {
        invalid("supervisor.pid is not a positive integer");
    }
    Json out = Json::object();
    out["version"] = 1;
    out["supervisor"] = Json{{"pid", *pid}, {"started_at", string_at(*supervisor, "started_at", "supervisor")}};
    if (value.contains("excubitor")) out["excubitor"] = canonical_excubitor_status(value["excubitor"]);
    const auto operations = value.find("operations");
    if (operations == value.end() || !operations->is_array()) invalid("operations is not an array");
    out["operations"] = Json::array();
    std::size_t index = 0;
    for (const Json& record : *operations) {
        out["operations"].push_back(parse_operation(record, "operations[" + std::to_string(index++) + "]"));
    }
    return out;
}

StateStore::StateStore(std::filesystem::path path, StateStoreOptions options)
    : path_(std::move(path)), options_(std::move(options)) {}

bool StateStore::has_recorded_backend() const {
    std::lock_guard lock(mutex_);
    const auto previous=read_existing();
    return previous && previous->contains("excubitor") && previous->at("excubitor").contains("pid") &&
           !previous->at("excubitor").at("pid").is_null();
}

void StateStore::initialize(long long pid, const std::string& started_at) {
    std::lock_guard lock(mutex_);
    const std::optional<Json> existing = read_existing();
    Json state = Json::object();
    state["version"] = 1;
    state["supervisor"] = Json{{"pid", pid}, {"started_at", started_at}};
    if (existing && existing->contains("excubitor")) state["excubitor"] = (*existing)["excubitor"];
    Json operations = Json::array();
    if (existing) {
        for (Json record : (*existing)["operations"]) {
            if (record["response"]["state"] == "accepted") {
                // { ...record, completed_at, response }: completed_at is new, so it goes last.
                const std::string id = record["operation_id"].get<std::string>();
                record.erase("completed_at");
                record["response"] = failed_response(id, "INTERRUPTED",
                                                     "supervisor restarted before the deferred operation completed");
                record["completed_at"] = started_at;
            }
            operations.push_back(std::move(record));
        }
    }
    keep_last(operations, options_.max_operations);
    state["operations"] = std::move(operations);
    state_ = state;
    persist_now(state);
}

std::optional<OperationRecord> StateStore::get_operation(const std::string& operation_id) const {
    std::lock_guard lock(mutex_);
    for (const Json& record : require_state()["operations"]) {
        if (record["operation_id"] == operation_id) return to_record(record);
    }
    return std::nullopt;
}

void StateStore::record_accepted(const std::string& operation_id, const std::string& target_key,
                                 const std::string& action, const std::string& accepted_at, const Json& response,
                                 const std::string& actor, const std::string& dispatch) {
    update(
        [&](Json& state) {
            Json record = Json::object();
            record["operation_id"] = operation_id;
            record["target_key"] = target_key;
            record["action"] = action;
            record["actor"] = actor;
            record["dispatch"] = dispatch;
            record["accepted_at"] = accepted_at;
            record["response"] = response;
            if (Json* existing = find_operation(state, operation_id)) *existing = std::move(record);
            else state["operations"].push_back(std::move(record));
            keep_last(state["operations"], options_.max_operations);
        },
        false);
}

void StateStore::record_completed(const std::string& operation_id, const std::string& completed_at,
                                  const Json& response) {
    update(
        [&](Json& state) {
            Json* record = find_operation(state, operation_id);
            if (record == nullptr) throw std::runtime_error("operation " + operation_id + " was not accepted");
            (*record)["completed_at"] = completed_at;
            (*record)["response"] = response;
        },
        true);
}

void StateStore::record_excubitor(const Json& status) {
    update([&](Json& state) { state["excubitor"] = status; }, true);
}

std::optional<Json> StateStore::excubitor_status() const {
    std::lock_guard lock(mutex_);
    const Json& state = require_state();
    if (!state.contains("excubitor")) return std::nullopt;
    return state["excubitor"];
}

Json StateStore::snapshot() const {
    std::lock_guard lock(mutex_);
    return require_state();
}

void StateStore::update(const std::function<void(Json&)>& mutate, bool commit_on_persist_failure) {
    std::lock_guard lock(mutex_);
    Json next = require_state();
    mutate(next);
    try {
        persist_now(next);
    } catch (...) {
        if (commit_on_persist_failure) state_ = std::move(next);
        throw;
    }
    state_ = std::move(next);
}

void StateStore::persist_now(const Json& state) const {
    if (options_.persist) {
        options_.persist(state);
        return;
    }
    lapilli::fs::write_file_atomic(path_, lapilli::json::stringify(state, 2) + "\n");
}

std::optional<Json> StateStore::read_existing() const {
    const lapilli::fs::ReadResult read = lapilli::fs::read_file(path_, kMaxStateBytes);
    if (read.status == lapilli::fs::ReadStatus::missing) return std::nullopt;
    if (read.status != lapilli::fs::ReadStatus::ok) throw StateFileError("local-control state: " + read.error);
    return parse_persisted_state(read.bytes);
}

const Json& StateStore::require_state() const {
    if (!state_) throw std::logic_error("local-control state store is not initialized");
    return *state_;
}

} // namespace excubitor::supervisor
