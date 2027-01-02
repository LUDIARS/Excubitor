// Domain: logging
#include "log/vestigium.hpp"

#include "common/json_fields.hpp"
#include "common/node_path.hpp"
#include "log/file_range.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/text.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>

namespace excubitor::log {
namespace {

using lapilli::Json;

template <std::size_t Count>
std::string one_of(const std::array<const char*, Count>& known, const std::string& value, const char* fallback) {
    return std::any_of(known.begin(), known.end(), [&value](const char* item) { return value == item; }) ? value : fallback;
}

constexpr std::array<const char*, 6> kLevels{"trace", "debug", "info", "warn", "error", "fatal"};
constexpr std::array<const char*, 4> kChannels{"stdout", "stderr", "app", "llm"};

} // namespace

std::string shared_logs_root(const env::Reader& env, const std::string& cwd) {
    const std::string given = lapilli::text::js_trim(env.get("VESTIGIUM_LOGS_DIR").value_or(""));
    return given.empty() ? node_path::resolve(node_path::dirname(node_path::resolve(cwd)), "logs") : node_path::resolve(cwd, given);
}

Json Record::to_json() const {
    Json out = Json::object();
    out["ts"] = ts;
    out["level"] = level;
    out["service"] = service;
    out["channel"] = channel;
    out["msg"] = msg;
    if (pid) out["pid"] = *pid;
    if (ctx) out["ctx"] = *ctx;
    return out;
}

std::optional<Record> parse_record(std::string_view line) {
    if (line.find_first_not_of(" \t\r\n") == std::string_view::npos) return std::nullopt;
    const auto value = lapilli::json::try_parse(lapilli::text::sanitize_utf8(line));
    if (!value || !value->is_object()) return std::nullopt;
    const auto ts = fields::number(*value, "ts");
    auto service = fields::text(*value, "service");
    auto msg = fields::text(*value, "msg");
    if (!ts || !service || !msg) return std::nullopt;
    Record record;
    record.ts = *ts;
    record.level = one_of(kLevels, fields::text_or_empty(*value, "level"), "info");
    record.service = std::move(*service);
    record.channel = one_of(kChannels, fields::text_or_empty(*value, "channel"), "app");
    record.msg = std::move(*msg);
    record.pid = fields::number(*value, "pid");
    if (const Json* ctx = fields::member(*value, "ctx"); ctx != nullptr && ctx->is_structured()) record.ctx = *ctx;
    return record;
}

std::vector<std::string> service_folders(const std::string& logs_root) {
    std::vector<std::string> names;
    std::error_code ec;
    for (std::filesystem::directory_iterator it(lapilli::fs::from_utf8(logs_root), ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code status_ec;
        if (it->symlink_status(status_ec).type() == std::filesystem::file_type::directory) names.push_back(lapilli::fs::to_utf8(it->path().filename()));
    }
    std::sort(names.begin(), names.end(), lapilli::text::JsLess{});
    return names;
}

std::string day_of(std::string_view name, std::string_view extension) {
    if (name.size() != 11 + extension.size() || name[10] != '.' || name.substr(11) != extension) return {};
    for (std::size_t i = 0; i < 10; ++i) {
        const bool dash = i == 4 || i == 7;
        if (dash ? name[i] != '-' : name[i] < '0' || name[i] > '9') return {};
    }
    return std::string(name.substr(0, 10));
}

std::string utc_day(double ms) {
    const auto days = std::chrono::floor<std::chrono::days>(std::chrono::sys_time<std::chrono::milliseconds>(std::chrono::milliseconds(static_cast<long long>(ms))));
    const std::chrono::year_month_day day{days};
    char text[32];
    std::snprintf(text, sizeof text, "%04d-%02u-%02u", static_cast<int>(day.year()), static_cast<unsigned>(day.month()), static_cast<unsigned>(day.day()));
    return text;
}

std::vector<std::string> day_files(const std::string& service_dir) {
    std::vector<std::string> names;
    std::error_code ec;
    for (std::filesystem::directory_iterator it(lapilli::fs::from_utf8(service_dir), ec), end; !ec && it != end; it.increment(ec)) {
        std::string name = lapilli::fs::to_utf8(it->path().filename());
        if (!day_of(name, "jsonl").empty()) names.push_back(std::move(name));
    }
    std::sort(names.rbegin(), names.rend());
    for (auto& name : names) name = node_path::join(service_dir, name);
    return names;
}

std::vector<Record> recent_records(const std::string& service_dir, const std::vector<std::string>& channels, std::size_t limit) {
    constexpr std::uint64_t kTail = 256 * 1024;
    std::vector<Record> out;
    for (const auto& file : day_files(service_dir)) {
        const auto size = file_size(file);
        if (!size) continue;  // compacted a moment ago
        const std::uint64_t offset = *size > kTail ? *size - kTail : 0;
        auto lines = lapilli::text::js_split(read_range(file, offset, static_cast<std::size_t>(*size - offset)), "\n");
        if (offset > 0 && !lines.empty()) lines.erase(lines.begin());  // begins in the middle of a line
        for (auto line = lines.rbegin(); line != lines.rend(); ++line) {
            auto record = parse_record(*line);
            if (!record || std::find(channels.begin(), channels.end(), record->channel) == channels.end()) continue;
            out.push_back(std::move(*record));
            if (out.size() >= limit) return out;
        }
    }
    return out;
}

} // namespace excubitor::log
