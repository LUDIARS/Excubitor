// Domain: logging
#include "log/vestigium_time.hpp"
#ifdef __linux__
#include <lapilli/json.hpp>
#include <algorithm>
#include <cerrno>
#include <dirent.h>
#include <fcntl.h>
#include <memory>
#include <string_view>
#include <sys/stat.h>
#include <unistd.h>

namespace excubitor::log {
namespace {
struct Descriptor {
    int fd;
    ~Descriptor() { if (fd >= 0) ::close(fd); }
};

bool daily_name(std::string_view name) {
    if (name.size() != 16 || !name.ends_with(".jsonl")) return false;
    for (std::size_t i = 0; i < 10; ++i) {
        if (i == 4 || i == 7) {
            if (name[i] != '-') return false;
        } else if (name[i] < '0' || name[i] > '9') return false;
    }
    return true;
}

std::optional<std::string> newest(int dir) {
    DIR* raw = ::fdopendir(dir);
    if (!raw) {
        ::close(dir);
        return {};
    }
    auto close = [](DIR* d) { ::closedir(d); };
    std::unique_ptr<DIR, decltype(close)> owner(raw, close);
    std::string name;
    for (;;) {
        errno = 0;
        auto* entry = ::readdir(raw);
        if (!entry) {
            if (errno || name.empty()) return {};
            return name;
        }
        if (daily_name(entry->d_name) && name < entry->d_name) name = entry->d_name;
    }
}

std::optional<double> last_record(std::string_view bytes, const std::string& service) {
    while (!bytes.empty()) {
        const auto pos = bytes.rfind('\n');
        const auto line = bytes.substr(pos == bytes.npos ? 0 : pos + 1);
        bytes = pos == bytes.npos ? std::string_view{} : bytes.substr(0, pos);
        if (line.empty()) continue;
        const auto doc = lapilli::json::try_parse(line);
        if (!doc || !doc->is_object()) continue;
        const auto ts = doc->find("ts"), code = doc->find("service"), msg = doc->find("msg");
        if (ts == doc->end() || !ts->is_number() || code == doc->end() || !code->is_string() ||
            msg == doc->end() || !msg->is_string()) continue;
        if (code->get_ref<const std::string&>() != service) return {};
        return ts->get<double>();
    }
    return {};
}
} // namespace

std::optional<double> last_seen_at(int root_fd, const std::set<std::string>& allowed,
                                   const std::string& service) {
    if (!allowed_log_service(root_fd, allowed, service)) return {};
    constexpr int flags = O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_DIRECTORY;
    Descriptor dir{::openat(root_fd, service.c_str(), flags)};
    if (dir.fd < 0) return {};
    const auto name = newest(::openat(dir.fd, ".", flags));
    if (!name) return {};
    Descriptor file{::openat(dir.fd, name->c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK)};
    struct stat before{}, after{};
    if (file.fd < 0 || ::fstat(file.fd, &before) || !S_ISREG(before.st_mode) ||
        before.st_nlink != 1 || before.st_size <= 0) return {};
    // Snapshot the original extent. Append-only writes are visible on the next call.
    const auto size = std::min<off_t>(before.st_size, 256 * 1024);
    const auto offset = before.st_size - size;
    std::string buffer(static_cast<std::size_t>(size), '\0');
    ssize_t n;
    do {
        n = ::pread(file.fd, buffer.data(), buffer.size(), offset);
    } while (n < 0 && errno == EINTR);
    if (n != size || ::fstatat(dir.fd, name->c_str(), &after, AT_SYMLINK_NOFOLLOW) ||
        after.st_dev != before.st_dev || after.st_ino != before.st_ino ||
        after.st_nlink != 1 || after.st_size < before.st_size) return {};
    std::string_view tail(buffer);
    if (offset) {
        const auto first = tail.find('\n');
        if (first == tail.npos) return {};
        tail.remove_prefix(first + 1);
    }
    return last_record(tail, service);
}
}
#else
namespace excubitor::log {
std::optional<double> last_seen_at(int, const std::set<std::string>&, const std::string&) { return {}; }
}
#endif
