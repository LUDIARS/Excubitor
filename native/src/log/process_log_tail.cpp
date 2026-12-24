// Domain: logging
#include "log/process_log_tail.hpp"

#include "common/json_fields.hpp"
#include "common/node_path.hpp"
#include "log/file_range.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/text.hpp>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <set>

namespace excubitor::log {
namespace {

using lapilli::Json;

constexpr std::size_t kChunk = 256 * 1024;
constexpr std::uint64_t kBackfill = 1024 * 1024;

} // namespace

ProcessLogTail::ProcessLogTail(ProcessLogTailOptions options)
    : options_(std::move(options)), state_path_(node_path::join(options_.log_dir, ".observer-offsets.json")) {
    const auto file = lapilli::fs::read_file(lapilli::fs::from_utf8(state_path_), 64u << 20);
    if (file.status == lapilli::fs::ReadStatus::missing) return;
    const auto state = file.status == lapilli::fs::ReadStatus::ok ? lapilli::json::try_parse(file.bytes) : std::nullopt;
    if (!state) {
        options_.log(40, "invalid process log offsets; rebuilding from bounded backfill", Json{{"path", state_path_}});
        return;
    }
    const Json* offsets = fields::member(*state, "offsets");
    if (fields::number(*state, "version") != 1 || offsets == nullptr || !offsets->is_object()) return;
    for (const auto& item : offsets->items()) {
        if (!item.value().is_number()) continue;
        const double value = item.value().get<double>();
        if (value >= 0 && std::floor(value) == value) offsets_[item.key()] = static_cast<std::uint64_t>(value);
    }
}

void ProcessLogTail::refresh(const Json& catalog) {
    std::filesystem::create_directories(lapilli::fs::from_utf8(options_.log_dir));
    std::set<std::string> wanted;
    for (const Json& service : fields::list(catalog, "services")) {
        const std::string code = fields::text_or_empty(service, "code");
        wanted.insert(code);
        for (const auto& [channel, suffix] : {std::pair{"stdout", ".out.log"}, std::pair{"stderr", ".err.log"}}) {
            if (cursors_.count({code, channel}) > 0) continue;
            Cursor cursor{code, channel, node_path::join(options_.log_dir, code + suffix), 0, {}, false};
            const std::uint64_t size = file_size(cursor.path).value_or(0);
            if (const auto saved = offsets_.find(cursor.path); saved != offsets_.end()) cursor.read = std::min(saved->second, size);
            else if (size > kBackfill) {
                cursor.read = size - kBackfill;
                cursor.skip_to_newline = true;
            }
            cursors_.emplace(std::pair{code, std::string(channel)}, std::move(cursor));
        }
    }
    std::erase_if(cursors_, [&wanted](const auto& item) { return wanted.count(item.first.first) == 0; });
}

void ProcessLogTail::tick() {
    for (auto& [key, cursor] : cursors_) {
        try {
            drain(cursor);
        } catch (const std::exception& error) {
            options_.log(40, "process log tail drain failed", Json{{"code", cursor.code}, {"channel", cursor.channel}, {"err", error.what()}});
        }
    }
    save_offsets();
}

void ProcessLogTail::commit(const Cursor& cursor) {
    offsets_[cursor.path] = cursor.read - cursor.pending.size();
    dirty_ = true;
}

void ProcessLogTail::drain(Cursor& cursor) {
    const std::uint64_t size = file_size(cursor.path).value_or(0);
    if (size < cursor.read) {  // rotated
        cursor.read = 0;
        cursor.pending.clear();
        cursor.skip_to_newline = false;
    }
    if (size == cursor.read) return;
    const std::string bytes = read_range(cursor.path, cursor.read, static_cast<std::size_t>(std::min<std::uint64_t>(kChunk, size - cursor.read)));
    if (bytes.empty()) return;
    const std::string text = cursor.pending + bytes;
    std::size_t start = 0;
    bool skip = cursor.skip_to_newline;
    if (skip) {
        const auto first = text.find('\n');
        if (first == std::string::npos) {
            cursor.read += bytes.size();
            cursor.pending.clear();
            commit(cursor);
            return;
        }
        start = first + 1;
        skip = false;
    }
    for (auto end = text.find('\n', start); end != std::string::npos; end = text.find('\n', start)) {
        std::string_view line(text.data() + start, end - start);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        if (line.size() > options_.max_line_bytes) {
            options_.log(40, "discarding oversized process log line", Json{{"code", cursor.code}, {"channel", cursor.channel}, {"bytes", line.size()}});
        } else if (!line.empty()) {
            // Throws: the cursor stays, and the next tick publishes this piece again.
            options_.publish({cursor.code, cursor.channel, options_.now_ms(), lapilli::text::sanitize_utf8(line)});
        }
        start = end + 1;
    }
    cursor.read += bytes.size();
    cursor.pending = text.substr(start);
    if (cursor.pending.size() > options_.max_line_bytes) {
        cursor.pending.clear();
        skip = true;
    }
    cursor.skip_to_newline = skip;
    commit(cursor);
}

void ProcessLogTail::save_offsets() {
    if (!dirty_) return;
    Json offsets = Json::object();
    for (const auto& [path, offset] : offsets_) offsets[path] = offset;
    const auto target = lapilli::fs::from_utf8(state_path_);
    auto temporary = target;
    temporary += ".native.tmp";
    // Once a second: replaced whole, but not forced to the disk each time.
    lapilli::fs::write_file(temporary, lapilli::json::stringify(Json{{"version", 1}, {"offsets", std::move(offsets)}}, 2) + "\n");
    std::filesystem::rename(temporary, target);
    dirty_ = false;
}

} // namespace excubitor::log
