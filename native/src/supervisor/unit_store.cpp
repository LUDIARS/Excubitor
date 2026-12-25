// Domain: local-control
#include "supervisor/unit_store.hpp"

#include "common/json_fields.hpp"
#include "supervisor/unit_log.hpp"

#include <lapilli/fs.hpp>

#include <algorithm>
#include <utility>

namespace excubitor::supervisor {
namespace {

constexpr std::size_t kMaxFileBytes = 16u << 20;

std::optional<UnitRecord> record_in(const Json& value) {
    UnitRecord out;
    out.operation_id = fields::text_or_empty(value, "operation_id");
    out.target_key = fields::text_or_empty(value, "target_key");
    out.action = fields::text_or_empty(value, "action");
    out.build = fields::text_or_empty(value, "build");
    out.actor = fields::text_or_empty(value, "actor");
    out.accepted_at = static_cast<long long>(fields::number(value, "accepted_at").value_or(0));
    if (const Json* units = fields::member(value, "units"); units != nullptr && units->is_array()) out.units = *units;
    if (const Json* response = fields::member(value, "response"); response != nullptr && response->is_object()) out.response = *response;
    if (out.operation_id.empty() || out.target_key.empty() || out.action.empty()) return std::nullopt;
    return out;
}

} // namespace

Json UnitRecord::json() const {
    return Json{{"operation_id", operation_id}, {"target_key", target_key}, {"action", action}, {"build", build},
                {"actor", actor}, {"accepted_at", accepted_at}, {"units", units}, {"response", response}};
}

bool UnitRecord::same_request(const UnitRecord& other) const {
    return target_key == other.target_key && action == other.action && build == other.build;
}

UnitStore::UnitStore(std::filesystem::path path, std::function<void(const std::string&)> persist, std::size_t max_operations)
    : path_(std::move(path)), persist_(std::move(persist)), max_operations_(max_operations) {}

std::optional<std::string> UnitStore::initialize(long long now_ms, const std::function<Json(const UnitRecord&)>& interrupted) {
    std::lock_guard lock(mutex_);
    records_.clear();
    const auto read = lapilli::fs::read_file(path_, kMaxFileBytes);
    if (read.status == lapilli::fs::ReadStatus::missing) return std::nullopt;
    if (read.status != lapilli::fs::ReadStatus::ok) return "unreadable: " + read.error;
    const auto parsed = lapilli::json::try_parse(read.bytes);
    if (!parsed || !parsed->is_object()) return "not a JSON object";
    std::optional<std::string> problem;
    for (const Json& value : fields::list(*parsed, "operations")) {
        auto record = record_in(value);
        if (!record) {
            problem = "an operation without its id, target or action was left out";
            continue;
        }
        if (record->response.is_null()) {
            record->units = interrupted_units(record->units, now_ms);
            record->response = interrupted(*record);
        }
        records_.push_back(std::move(*record));
    }
    write();
    return problem;
}

std::optional<UnitRecord> UnitStore::get(const std::string& operation_id) const {
    std::lock_guard lock(mutex_);
    const auto found = std::ranges::find(records_, operation_id, &UnitRecord::operation_id);
    return found == records_.end() ? std::nullopt : std::optional(*found);
}

void UnitStore::accept(const UnitRecord& record) {
    std::lock_guard lock(mutex_);
    auto before = records_;
    records_.push_back(record);
    if (records_.size() > max_operations_) records_.erase(records_.begin(), records_.end() - static_cast<std::ptrdiff_t>(max_operations_));
    try {
        write();
    } catch (...) {
        records_ = std::move(before);
        throw;
    }
}

void UnitStore::set_units(const std::string& operation_id, const Json& units) {
    std::lock_guard lock(mutex_);
    auto* record = find(operation_id);
    if (!record) return;
    record->units = units;
    write();
}

void UnitStore::complete(const std::string& operation_id, const Json& units, const Json& response) {
    std::lock_guard lock(mutex_);
    auto* record = find(operation_id);
    if (!record) return;
    record->units = units;
    record->response = response;
    write();
}

UnitRecord* UnitStore::find(const std::string& operation_id) {
    const auto found = std::ranges::find(records_, operation_id, &UnitRecord::operation_id);
    return found == records_.end() ? nullptr : &*found;
}

void UnitStore::write() const {
    Json operations = Json::array();
    for (const auto& record : records_) operations.push_back(record.json());
    const std::string text = lapilli::json::stringify(Json{{"version", 1}, {"operations", std::move(operations)}}) + "\n";
    if (persist_) persist_(text);
    else lapilli::fs::write_file_atomic(path_, text);
}

} // namespace excubitor::supervisor
