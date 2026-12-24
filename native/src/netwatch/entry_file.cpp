// Domain: network-watch
#include "netwatch/entry_file.hpp"

#include "common/iso_datetime.hpp"
#include "common/json_fields.hpp"
#include "process/process_log.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/text.hpp>

#include <algorithm>
#include <limits>
#include <regex>
#include <stdexcept>

namespace excubitor::netwatch {
namespace {

using lapilli::Json;

constexpr std::size_t kMostBytes = 1u << 20;

std::string required_text(const Json& entry, const char* key, bool filled) {
    const auto value = fields::text(entry, key);
    if (!value || (filled && value->empty())) throw std::runtime_error(std::string(key) + " が無い");
    return *value;
}

long long required_time(const Json& entry, const char* key) {
    const auto time = parse_iso_datetime(required_text(entry, key, true));
    if (!time) throw std::runtime_error(std::string(key) + " が日時ではない");
    return *time;
}

} // namespace

std::optional<std::string> read_small_file(const std::string& path) {
    auto file = lapilli::fs::read_file(lapilli::fs::from_utf8(path), kMostBytes);
    switch (file.status) {
        case lapilli::fs::ReadStatus::ok: return std::move(file.bytes);
        case lapilli::fs::ReadStatus::missing: return std::nullopt;
        case lapilli::fs::ReadStatus::too_large: throw std::runtime_error(std::to_string(kMostBytes) + " バイトを超えている");
        default: throw std::runtime_error(file.error);
    }
}

std::vector<TimedEntry> EntryFile::parse(const std::string& text) const {
    static const std::regex kUuid("^[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}$");
    std::string why;
    const auto document = lapilli::json::try_parse(text, {}, &why);
    if (!document) throw std::runtime_error(why);
    if (fields::text_or_empty(*document, "format") != format_.format || fields::number(*document, "version") != 1.0) {
        throw std::runtime_error("format が " + format_.format + " の 1 版ではない");
    }
    const Json* list = fields::member(*document, format_.list_key.c_str());
    if (list == nullptr || !list->is_array()) throw std::runtime_error(format_.list_key + " が無い");
    std::vector<TimedEntry> out;
    for (const Json& item : *list) {
        TimedEntry entry;
        entry.id = required_text(item, "id", true);
        if (!std::regex_match(entry.id, kUuid)) throw std::runtime_error("id が UUID ではない");
        if (!format_.kinds.empty()) {
            entry.kind = required_text(item, "kind", true);
            if (std::find(format_.kinds.begin(), format_.kinds.end(), entry.kind) == format_.kinds.end()) throw std::runtime_error("kind が不正");
        }
        entry.value = required_text(item, format_.value_key.c_str(), true);
        entry.reason = required_text(item, "reason", false);
        entry.created_by = required_text(item, "created_by", false);
        entry.created_at_ms = required_time(item, "created_at");
        const bool stays = format_.may_stay && item.contains("expires_at") && item["expires_at"].is_null();
        if (!stays) entry.expires_at_ms = required_time(item, "expires_at");
        out.push_back(std::move(entry));
    }
    return out;
}

std::string EntryFile::render(const std::vector<TimedEntry>& entries) const {
    Json list = Json::array();
    for (const auto& entry : entries) {
        Json item = Json::object();
        item["id"] = entry.id;
        if (!format_.kinds.empty()) item["kind"] = entry.kind;
        item[format_.value_key] = entry.value;
        item["reason"] = entry.reason;
        item["created_by"] = entry.created_by;
        item["created_at"] = process::iso_time(entry.created_at_ms);
        item["expires_at"] = entry.expires_at_ms ? Json(process::iso_time(*entry.expires_at_ms)) : Json(nullptr);
        list.push_back(std::move(item));
    }
    Json document = Json::object();
    document["format"] = format_.format;
    document["version"] = 1;
    document[format_.list_key] = std::move(list);
    return lapilli::json::stringify(document, 2) + "\n";
}

void EntryFile::use(const std::string& path) {
    std::lock_guard lock(mutex_);
    if (path == path_) return;
    path_ = path;
    ++revision_;
    entries_.clear();
    failure_.reset();
    try {
        if (const auto text = read_small_file(path)) entries_ = parse(*text);
    } catch (const std::exception& error) {
        failure_ = format_.file_name + "を読めない: " + error.what();
    }
}

std::optional<std::string> EntryFile::failure() const {
    std::lock_guard lock(mutex_);
    return failure_;
}

long long EntryFile::revision() const {
    std::lock_guard lock(mutex_);
    return revision_;
}

std::vector<TimedEntry> EntryFile::active() const {
    std::vector<TimedEntry> out;
    const long long now = deps_.now_ms();
    for (const auto& entry : entries_) {
        if (!entry.expires_at_ms || *entry.expires_at_ms > now) out.push_back(entry);
    }
    std::stable_sort(out.begin(), out.end(), [](const TimedEntry& a, const TimedEntry& b) {
        constexpr long long kNever = std::numeric_limits<long long>::min();
        return std::pair(a.expires_at_ms.value_or(kNever), a.created_at_ms) < std::pair(b.expires_at_ms.value_or(kNever), b.created_at_ms);
    });
    return out;
}

std::vector<TimedEntry> EntryFile::list() const {
    std::lock_guard lock(mutex_);
    return active();
}

void EntryFile::store(std::vector<TimedEntry> entries) {
    lapilli::fs::write_file_atomic(lapilli::fs::from_utf8(path_), render(entries));
    entries_ = std::move(entries);
    ++revision_;
}

EntryChange EntryFile::commit(std::vector<TimedEntry> entries, TimedEntry changed) {
    try {
        store(std::move(entries));
    } catch (const std::exception& error) {
        return {std::nullopt, 503, format_.file_name + "を書けない: " + error.what(), std::nullopt};
    }
    return {std::move(changed), 200, {}, std::nullopt};
}

EntryChange EntryFile::add(TimedEntry entry, std::optional<long long> ttl_ms, std::size_t most) {
    std::lock_guard lock(mutex_);
    if (failure_) return {std::nullopt, 503, *failure_, std::nullopt};
    auto entries = active();
    for (const auto& known : entries) {
        if (known.kind == entry.kind && lapilli::text::ascii_iequals(known.value, entry.value)) return {std::nullopt, 409, format_.duplicate, known};
    }
    if (entries.size() >= most) return {std::nullopt, 409, format_.subject + " " + std::to_string(most) + " 件まで", std::nullopt};
    entry.id = deps_.new_id();
    entry.created_at_ms = deps_.now_ms();
    if (ttl_ms) entry.expires_at_ms = entry.created_at_ms + *ttl_ms;
    entries.push_back(entry);
    return commit(std::move(entries), std::move(entry));
}

EntryChange EntryFile::remove(const std::string& id) {
    std::lock_guard lock(mutex_);
    if (failure_) return {std::nullopt, 503, *failure_, std::nullopt};
    auto entries = entries_;
    const auto found = std::find_if(entries.begin(), entries.end(), [&id](const TimedEntry& entry) { return entry.id == id; });
    if (found == entries.end()) return {std::nullopt, 404, format_.missing, std::nullopt};
    TimedEntry removed = std::move(*found);
    entries.erase(found);
    return commit(std::move(entries), std::move(removed));
}

void EntryFile::expire() {
    std::lock_guard lock(mutex_);
    if (failure_) return;
    auto entries = active();
    if (entries.size() != entries_.size()) store(std::move(entries));
}

} // namespace excubitor::netwatch
