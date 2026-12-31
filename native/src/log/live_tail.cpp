// Domain: logging
#include "log/live_tail.hpp"
#include "log/vestigium_time.hpp"
#ifdef __linux__
#include <lapilli/json.hpp>
#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdio>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace excubitor::log {
void LiveTail::stop() {
    day_.clear();
    cursor_ = {};
}

#ifdef __linux__
namespace {
struct Handle {
    int fd;
    ~Handle() { if (fd >= 0) ::close(fd); }
};
}

bool LiveTail::publish(std::int64_t now, Ring& ring) {
    const auto& line = cursor_.partial;
    if (line.find_first_not_of(" \t\r\v\f") == std::string::npos) return true;
    auto channel = Channel::out;
    std::string_view text = line;
    const auto doc = lapilli::json::try_parse(line);
    if (doc && doc->is_object()) {
        if (auto s = doc->find("service"); s != doc->end() && (!s->is_string() || *s != code_))
            return true;
        if (auto c = doc->find("channel"); c != doc->end() && *c == "stderr") channel = Channel::err;
        if (auto t = doc->find("ts"); t != doc->end() && t->is_number()) {
            const double ms = t->get<double>();
            if (!(ms >= -8640000000000000. && ms <= 8640000000000000.)) return true;
            now = static_cast<std::int64_t>(ms);
        }
        if (auto m = doc->find("msg"); m != doc->end() && m->is_string())
            text = m->get_ref<const std::string&>();
    }
    auto summary = summarize(channel,text);
    if (exact_labels_) {
        for (auto label : {Literal::trace,Literal::debug,Literal::info,Literal::warn,Literal::error,
                           Literal::fatal,Literal::started,Literal::stopped,Literal::failed}) {
            if (text == literal_text(label)) { summary.literal = label; break; }
        }
    }
    return ring.append(code_, channel, now, summary);
}

bool LiveTail::drain(int dir, std::int64_t now, Ring& ring, bool initial) {
    Handle file{::openat(dir, day_.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC)};
    if (file.fd < 0) return !exact_labels_ && errno == ENOENT;
    struct stat st{};
    if (::fstat(file.fd, &st) || !S_ISREG(st.st_mode) || st.st_nlink != 1 || st.st_size < 0) return false;
    const auto size = static_cast<std::uint64_t>(st.st_size);
    if (cursor_.inode != st.st_ino || cursor_.device != st.st_dev || size < cursor_.offset) {
        cursor_ = {};
        cursor_.inode = st.st_ino;
        cursor_.device = st.st_dev;
    }
    if (initial) cursor_.offset = size;
    std::array<char, 16384> buffer;
    while (cursor_.offset < size) {
        const auto need = std::min<std::uint64_t>(buffer.size(), size - cursor_.offset);
        const auto n = ::pread(file.fd, buffer.data(), need, static_cast<off_t>(cursor_.offset));
        if (n < 0 && errno == EINTR) continue;
        struct stat current{};
        if (n != static_cast<ssize_t>(need) ||
            ::fstatat(dir, day_.c_str(), &current, AT_SYMLINK_NOFOLLOW) ||
            current.st_ino != st.st_ino || current.st_dev != st.st_dev ||
            current.st_nlink != 1 || current.st_size < st.st_size) return false;
        for (char c : std::string_view(buffer.data(), need)) {
            if (c == '\n') {
                if (!cursor_.discard && !publish(now, ring)) return false;
                cursor_.partial.clear();
                cursor_.discard = false;
            } else if (!cursor_.discard) {
                if (cursor_.partial.size() < 1024 * 1024) cursor_.partial.push_back(c);
                else {
                    cursor_.partial.clear();
                    cursor_.discard = true;
                }
            }
            ++cursor_.offset;
        }
    }
    return true;
}

bool LiveTail::poll(int root, const std::set<std::string>& allowed,
                    std::chrono::sys_time<std::chrono::milliseconds> now, Ring& ring) {
    using namespace std::chrono;
    if (!allowed_log_service(root, allowed, code_)) {
        stop();
        return false;
    }
    Handle dir{::openat(root, code_.c_str(), O_DIRECTORY | O_RDONLY | O_NOFOLLOW | O_CLOEXEC)};
    struct stat st{};
    if (dir.fd < 0 || ::fstat(dir.fd, &st)) {
        stop();
        return false;
    }
    if (directory_ != st.st_ino || device_ != st.st_dev) stop();
    directory_ = st.st_ino;
    device_ = st.st_dev;
    const year_month_day date{floor<days>(now)};
    char today[32];
    std::snprintf(today, sizeof(today), "%04d-%02u-%02u.jsonl", int(date.year()),
                  unsigned(date.month()), unsigned(date.day()));
    const bool initial = day_.empty();
    const auto ms = now.time_since_epoch().count();
    if (day_ != today) {
        if (!initial && !drain(dir.fd, ms, ring, false)) return false;
        day_ = today;
        cursor_ = {};
    }
    const bool ok = drain(dir.fd, ms, ring, initial);
    if (!ok && initial) stop();
    return ok;
}
#else
bool LiveTail::poll(int, const std::set<std::string>&, std::chrono::sys_time<std::chrono::milliseconds>, Ring&) {
    return false;
}
#endif
}
