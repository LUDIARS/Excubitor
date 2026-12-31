// Domain: logging
// Isolated observer for one logical stream. File IO, clock and durable storage belong to the caller.
#pragma once
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace excubitor::log {

enum class Channel { out, err };
enum class Level { unknown, trace, debug, info, warn, error, fatal };
enum class Event { redacted, started, stopped, failed };
// A level inferred from arbitrary text never proves the text itself.
// Only an exact, fixed label may round-trip on the opt-in recent reader.
enum class Literal { unavailable, trace, debug, info, warn, error, fatal, started, stopped, failed };
inline constexpr std::string_view literal_text(Literal value) {
    constexpr std::string_view labels[]{"","trace","debug","info","warn","error","fatal","started","stopped","failed"};
    return labels[static_cast<unsigned>(value)];
}
inline constexpr std::string_view level_text(Level value) {
    constexpr std::string_view levels[]{"","trace","debug","info","warn","error","fatal"};
    return levels[static_cast<unsigned>(value)];
}
struct Summary {
    Level level;
    Event event;
    Literal literal = Literal::unavailable;
};
// Nothing from the raw line can escape except these enums.
Summary summarize(Channel channel, std::string_view line);

struct Checkpoint {
    std::uint64_t generation = 0; // caller's file identity, changed on replacement
    std::uint64_t committed = 0;
    bool discard = false;
};

class Tail {
public:
    explicit Tail(Channel channel, std::size_t max_line = 1024 * 1024);
    // Returns the byte offset to request. No observation (missing file) means do not call begin.
    std::uint64_t begin(std::uint64_t generation, std::uint64_t size, std::optional<Checkpoint> saved = {});
    // Reject stale / non-contiguous reads. A sink failure leaves this chunk replayable.
    bool feed(std::uint64_t generation, std::uint64_t offset, std::string_view bytes,
              const std::function<bool(Summary)>& sink);
    Checkpoint checkpoint() const { return state_; }

private:
    Channel channel_;
    std::size_t max_line_;
    Checkpoint state_;
    std::uint64_t next_ = 0;
    std::string partial_;
    bool initialized_ = false;
};

struct Entry {
    std::uint64_t id;
    std::string code; // trusted catalog key only
    Channel channel;
    std::int64_t time_ms;
    Summary summary;
};

struct Filter {
    std::optional<std::set<std::string>> codes;
    std::optional<Level> level;
    std::optional<Channel> channel;
};

class Ring {
public:
    Ring(std::set<std::string> catalog, std::size_t per_service = 2000, std::size_t global = 20000);
    bool append(const std::string& code, Channel channel, std::int64_t at, Summary summary);
    std::vector<Entry> recent(const Filter& filter, std::size_t limit, const std::optional<std::string>& service = {}) const;
    void resize(std::size_t per_service, std::size_t global);

private:
    mutable std::mutex mutex_;
    std::size_t per_service_, global_;
    std::uint64_t next_id_ = 1;
    std::map<std::string, std::deque<Entry>> services_;
    std::deque<Entry> all_;
};

} // namespace excubitor::log
