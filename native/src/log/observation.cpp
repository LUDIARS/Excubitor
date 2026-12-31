// Domain: logging
#include "log/observation.hpp"
#include <lapilli/json.hpp>
#include <lapilli/text.hpp>
#include <algorithm>
#include <limits>
#include <stdexcept>

namespace excubitor::log {
namespace {

Level infer(std::string_view line) {
    Level highest = Level::unknown;
    const auto word = [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
    };
    const auto lower = lapilli::text::ascii_lower(line);
    for (std::size_t i = 0; i < lower.size();) {
        if (!word(lower[i])) { ++i; continue; }
        const auto start = i;
        while (i < lower.size() && word(lower[i])) ++i;
        const auto part = std::string_view(lower).substr(start, i - start);
        if (part == "fatal") return Level::fatal;
        if (part == "error" || part == "err" || part == "exception" || part == "traceback") highest = Level::error;
        if (part == "warn" || part == "warning") highest = std::max(highest, Level::warn);
        if (part == "info") highest = std::max(highest, Level::info);
        if (part == "debug") highest = std::max(highest, Level::debug);
        if (part == "trace") highest = std::max(highest, Level::trace);
    }
    return highest;
}

void trim(std::deque<Entry>& entries, std::size_t limit) {
    while (entries.size() > limit) entries.pop_front();
}

} // namespace

Summary summarize(Channel channel, std::string_view line) {
    Summary result{channel == Channel::err ? Level::error : Level::unknown, Event::redacted};
    const auto parsed = lapilli::json::try_parse(line);
    if (!parsed || !parsed->is_object()) {
        // Never fall back to scanning private fields of malformed structured records.
        const auto start = line.find_first_not_of(" \t\r\n");
        if (!parsed && channel == Channel::out && start != std::string_view::npos &&
            line[start] != '{' && line[start] != '[') result.level = infer(line);
        return result;
    }
    // Structured records may carry arbitrary private fields. Read only the two labels.
    if (channel == Channel::out) {
        const auto level = parsed->find("level");
        if (level != parsed->end()) {
            if (level->is_string()) result.level = infer(level->get_ref<const std::string&>());
            else if (*level == 10) result.level = Level::trace;
            else if (*level == 20) result.level = Level::debug;
            else if (*level == 30) result.level = Level::info;
            else if (*level == 40) result.level = Level::warn;
            else if (*level == 50) result.level = Level::error;
            else if (*level == 60) result.level = Level::fatal;
        }
    }
    const auto it = parsed->find("event");
    if (it == parsed->end()) return result;
    if (*it == "started") result.event = Event::started;
    if (*it == "stopped") result.event = Event::stopped;
    if (*it == "failed") result.event = Event::failed;
    return result;
}

Tail::Tail(Channel channel, std::size_t max_line) : channel_(channel), max_line_(max_line) {
    if (!max_line) throw std::invalid_argument("empty line budget");
}

std::uint64_t Tail::begin(std::uint64_t generation, std::uint64_t size, std::optional<Checkpoint> saved) {
    constexpr std::uint64_t backfill = 1024 * 1024;
    if (initialized_ && generation == state_.generation && size >= next_) return next_;
    partial_.clear();
    state_ = {generation, 0, false};
    if (!initialized_) {
        if (saved && saved->generation == generation && saved->committed <= size) state_ = *saved;
        else if (!saved && size > backfill) state_ = {generation, size - backfill, true};
    }
    initialized_ = true;
    next_ = state_.committed;
    return next_;
}

bool Tail::feed(std::uint64_t generation, std::uint64_t offset, std::string_view bytes,
                const std::function<bool(Summary)>& sink) {
    if (!initialized_ || generation != state_.generation || offset != next_ ||
        bytes.size() > std::numeric_limits<std::uint64_t>::max() - offset) return false;
    auto next = state_;
    auto pending = partial_;
    for (char c : bytes) {
        ++offset;
        if (c == '\n') {
            if (!pending.empty() && pending.back() == '\r') pending.pop_back();
            if (!next.discard && !pending.empty() && !sink(summarize(channel_, pending))) return false;
            pending.clear();
            next.discard = false;
            next.committed = offset;
        } else if (next.discard) {
            next.committed = offset;
        } else if (pending.size() < max_line_ || (pending.size() == max_line_ && c == '\r')) {
            pending.push_back(c);
        } else {
            pending.clear();
            next.discard = true;
            next.committed = offset;
        }
    }
    partial_ = std::move(pending);
    next_ = offset;
    state_ = next;
    return true;
}

Ring::Ring(std::set<std::string> catalog, std::size_t per_service, std::size_t global) {
    for (const auto& code : catalog) services_.try_emplace(code);
    resize(per_service, global);
}

void Ring::resize(std::size_t per_service, std::size_t global) {
    if (!per_service || !global) throw std::invalid_argument("empty ring capacity");
    std::lock_guard lock(mutex_);
    per_service_ = per_service;
    global_ = global;
    trim(all_, global_);
    for (auto& pair : services_) trim(pair.second, per_service_);
}

bool Ring::append(const std::string& code, Channel channel, std::int64_t at, Summary summary) {
    std::lock_guard lock(mutex_);
    const auto it = services_.find(code);
    if (it == services_.end()) return false;
    Entry entry{next_id_++, code, channel, at, summary};
    all_.push_back(entry);
    it->second.push_back(std::move(entry));
    trim(all_, global_);
    trim(it->second, per_service_);
    return true;
}

std::vector<Entry> Ring::recent(const Filter& filter, std::size_t limit, const std::optional<std::string>& service) const {
    std::lock_guard lock(mutex_);
    if (service && !services_.contains(*service)) return {};
    const auto& entries = service ? services_.at(*service) : all_;
    std::vector<Entry> result;
    for (auto it = entries.rbegin(); it != entries.rend() && result.size() < limit; ++it) {
        if (filter.codes && !filter.codes->contains(it->code)) continue;
        if (filter.level && it->summary.level != *filter.level) continue;
        if (filter.channel && it->channel != *filter.channel) continue;
        result.push_back(*it);
    }
    return result;
}

} // namespace excubitor::log
