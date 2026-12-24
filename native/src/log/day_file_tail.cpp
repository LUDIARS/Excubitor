// Domain: logging
#include "log/day_file_tail.hpp"

#include "common/json_fields.hpp"
#include "common/node_path.hpp"
#include "log/file_range.hpp"
#include "log/vestigium.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/text.hpp>

#include <filesystem>

namespace excubitor::log {
namespace {

using lapilli::Json;

/** One read of a file that grew much while nobody looked. */
constexpr std::uint64_t kChunk = 4 * 1024 * 1024;

} // namespace

std::vector<std::string> DayFileTail::codes() const {
    std::vector<std::string> out;
    for (const auto& [code, state] : states_) out.push_back(code);
    return out;
}

void DayFileTail::follow(const std::string& code, const std::string& dir) {
    if (states_.count(code) > 0) return;
    std::error_code ec;
    std::filesystem::create_directories(lapilli::fs::from_utf8(dir), ec);
    if (ec) options_.log(40, "failed to ensure logs dir", Json{{"code", code}, {"err", ec.message()}});
    State state{dir, utc_day(static_cast<double>(options_.now_ms())), 0, {}};
    state.offset = file_size(node_path::join(dir, state.day + ".jsonl")).value_or(0);
    states_.emplace(code, std::move(state));
}

void DayFileTail::refresh(const Json& catalog) {
    std::map<std::string, std::string> wanted;
    for (const Json& service : fields::list(catalog, "services")) {
        const std::string path = fields::text_or_empty(service, "log_path");
        if (!path.empty()) wanted[fields::text_or_empty(service, "code")] = node_path::resolve(options_.cwd, path);
    }
    for (const auto& code : service_folders(options_.logs_root)) wanted.emplace(code, node_path::join(options_.logs_root, code));
    for (const auto& [code, dir] : wanted) follow(code, dir);
    std::erase_if(states_, [&wanted](const auto& item) { return wanted.count(item.first) == 0; });
}

void DayFileTail::tick() {
    if (ticks_++ % 10 == 0) {
        for (const auto& code : service_folders(options_.logs_root)) follow(code, node_path::join(options_.logs_root, code));
    }
    const std::string today = utc_day(static_cast<double>(options_.now_ms()));
    for (auto& [code, state] : states_) {
        try {
            read_more(code, state);
            if (today == state.day) continue;
            state.day = today;
            state.offset = 0;
            state.pending.clear();
            read_more(code, state);
        } catch (const std::exception& error) {
            options_.log(40, "drain failed", Json{{"code", code}, {"err", error.what()}});
        }
    }
}

void DayFileTail::read_more(const std::string& code, State& state) {
    const std::string path = node_path::join(state.dir, state.day + ".jsonl");
    const auto size = file_size(path);
    if (!size) return;
    if (*size < state.offset) {
        state.offset = 0;
        state.pending.clear();
    }
    while (state.offset < *size) {
        const std::string bytes = read_range(path, state.offset, static_cast<std::size_t>(std::min(kChunk, *size - state.offset)));
        if (bytes.empty()) return;
        state.offset += bytes.size();
        state.pending += bytes;
        std::size_t start = 0;
        for (auto end = state.pending.find('\n'); end != std::string::npos; end = state.pending.find('\n', start)) {
            publish(code, std::string_view(state.pending).substr(start, end - start));
            start = end + 1;
        }
        state.pending.erase(0, start);
    }
}

void DayFileTail::publish(const std::string& code, std::string_view raw) {
    const std::string line = lapilli::text::sanitize_utf8(raw);
    if (lapilli::text::js_trim(line).empty()) return;
    LogLine out{code, "stdout", options_.now_ms(), line};
    // Any JSON object counts here, not only a whole Vestigium record.
    if (const auto value = lapilli::json::try_parse(line)) {
        if (const auto ts = fields::number(*value, "ts")) out.ts = static_cast<long long>(*ts);
        if (fields::text(*value, "channel") == "stderr") out.channel = "stderr";
        if (auto msg = fields::text(*value, "msg")) out.line = std::move(*msg);
    }
    options_.publish(out);
}

} // namespace excubitor::log
