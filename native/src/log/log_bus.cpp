// Domain: logging
#include "log/log_bus.hpp"

#include "common/json_fields.hpp"

#include <lapilli/text.hpp>

#include <algorithm>

namespace excubitor::log {
namespace {

bool word_char(char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_'; }

/** /\bword\b/ in lower-case text. */
bool has_word(const std::string& text, const char* word) {
    const std::string needle = word;
    for (auto at = text.find(needle); at != std::string::npos; at = text.find(needle, at + 1)) {
        const auto end = at + needle.size();
        if ((at == 0 || !word_char(text[at - 1])) && (end == text.size() || !word_char(text[end]))) return true;
    }
    return false;
}

void keep_last(std::deque<BufferedLine>& lines, std::size_t count) {
    while (lines.size() > count) lines.pop_front();
}

} // namespace

std::optional<std::string> infer_level(const std::string& channel, const std::string& line) {
    if (channel == "stderr") return "error";
    const std::string text = lapilli::text::ascii_lower(line);
    if (has_word(text, "fatal")) return "fatal";
    for (const char* word : {"error", "err", "exception", "traceback"}) {
        if (has_word(text, word)) return "error";
    }
    if (has_word(text, "warn") || has_word(text, "warning")) return "warn";
    for (const char* word : {"info", "debug", "trace"}) {
        if (has_word(text, word)) return word;
    }
    return std::nullopt;
}

lapilli::Json BufferedLine::to_json() const {
    lapilli::Json out = lapilli::Json::object();
    out["id"] = id;
    out["code"] = line.code;
    out["channel"] = line.channel;
    out["ts"] = line.ts;
    out["level"] = fields::or_null(level);
    out["line"] = line.line;
    return out;
}

void LogBus::configure(const RingSizes& sizes) {
    std::lock_guard lock(mutex_);
    sizes_ = sizes;
    keep_last(global_, sizes.global);
    for (auto& [code, lines] : by_code_) keep_last(lines, sizes.per_service);
}

void LogBus::publish(const LogLine& line) {
    {
        BufferedLine buffered{0, line, infer_level(line.channel, line.line)};
        std::lock_guard lock(mutex_);
        buffered.id = next_id_++;
        auto& own = by_code_[line.code];
        own.push_back(buffered);
        keep_last(own, sizes_.per_service);
        global_.push_back(std::move(buffered));
        keep_last(global_, sizes_.global);
    }
    std::lock_guard lock(listener_mutex_);
    for (const auto& [id, listener] : listeners_) {
        try {
            listener(line);
        } catch (const std::exception&) {
            // One listener's trouble is not the others'.
        }
    }
}

std::uint64_t LogBus::subscribe(Listener listener) {
    std::lock_guard lock(listener_mutex_);
    listeners_[next_listener_] = std::move(listener);
    return next_listener_++;
}

void LogBus::unsubscribe(std::uint64_t id) {
    std::lock_guard lock(listener_mutex_);
    listeners_.erase(id);
}

std::vector<BufferedLine> LogBus::recent(const std::optional<std::set<std::string>>& codes, std::size_t limit) const {
    std::vector<BufferedLine> out;
    std::lock_guard lock(mutex_);
    for (auto it = global_.rbegin(); it != global_.rend() && out.size() < limit; ++it) {
        if (!codes || codes->count(it->line.code) > 0) out.push_back(*it);
    }
    return out;
}

std::vector<BufferedLine> LogBus::recent_of(const std::string& code, std::size_t limit) const {
    std::vector<BufferedLine> out;
    std::lock_guard lock(mutex_);
    const auto found = by_code_.find(code);
    if (found == by_code_.end()) return out;
    for (auto it = found->second.rbegin(); it != found->second.rend() && out.size() < limit; ++it) out.push_back(*it);
    return out;
}

} // namespace excubitor::log
