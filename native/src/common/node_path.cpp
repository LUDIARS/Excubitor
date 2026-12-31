// Domain: shared-primitives
#include "common/node_path.hpp"

#include <lapilli/fs.hpp>

#include <filesystem>

namespace excubitor::node_path {

namespace {

namespace stdfs = std::filesystem;

bool is_sep(char c, bool windows) { return c == '/' || (windows && c == '\\'); }

bool is_drive_letter(char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'); }

std::string normalized(const stdfs::path& path) {
    std::string out = lapilli::fs::to_utf8(path.lexically_normal());
    const std::size_t root = lapilli::fs::to_utf8(path.lexically_normal().root_path()).size();
    while (out.size() > root && out.size() > 1 && (out.back() == '/' || out.back() == '\\')) out.pop_back();
    return out;
}

/** Node's dirname loop (lib/path.js) from `root_end`; `root_end` < 0 means "no root". */
std::string dirname_from(std::string_view p, std::ptrdiff_t root_end, std::size_t offset, bool windows) {
    std::ptrdiff_t end = -1;
    bool matched_slash = true;
    for (std::ptrdiff_t i = static_cast<std::ptrdiff_t>(p.size()) - 1; i >= static_cast<std::ptrdiff_t>(offset); --i) {
        if (is_sep(p[static_cast<std::size_t>(i)], windows)) {
            if (!matched_slash) {
                end = i;
                break;
            }
        } else {
            matched_slash = false;
        }
    }
    if (end == -1) {
        if (root_end == -1) return ".";
        end = root_end;
    }
    return std::string(p.substr(0, static_cast<std::size_t>(end)));
}

} // namespace

std::string resolve(std::string_view base, std::string_view relative) {
    const stdfs::path rel = lapilli::fs::from_utf8(relative);
    if (!relative.empty() && rel.is_absolute()) return normalized(rel);
    stdfs::path full = lapilli::fs::from_utf8(base);
    if (!full.is_absolute()) full = stdfs::absolute(full);
    if (!relative.empty()) full /= rel;
    return normalized(full);
}

std::string join(std::string_view a, std::string_view b) {
    return normalized(lapilli::fs::from_utf8(a) / lapilli::fs::from_utf8(b));
}

std::string win32_dirname(std::string_view p) {
    if (p.empty()) return ".";
    std::ptrdiff_t root_end = -1;
    std::size_t offset = 0;
    if (p.size() == 1) return is_sep(p[0], true) ? std::string(p) : ".";
    if (is_sep(p[0], true)) {
        root_end = 1;
        offset = 1;
    } else if (is_drive_letter(p[0]) && p[1] == ':') {
        root_end = 2;
        offset = 2;
        if (p.size() > 2 && is_sep(p[2], true)) {
            root_end = 3;
            offset = 3;
        }
    }
    return dirname_from(p, root_end, offset, true);
}

std::string posix_dirname(std::string_view p) {
    if (p.empty()) return ".";
    const bool has_root = p[0] == '/';
    std::string out = dirname_from(p, -1, 1, false);
    if (out == ".") return has_root ? "/" : ".";
    if (has_root && out.size() == 1) return "//";
    return out;
}

std::string dirname(std::string_view p) {
#ifdef _WIN32
    return win32_dirname(p);
#else
    return posix_dirname(p);
#endif
}

bool is_absolute(std::string_view p) {
#ifdef _WIN32
    if (!p.empty() && is_sep(p[0], true)) return true;
    return p.size() > 2 && is_drive_letter(p[0]) && p[1] == ':' && is_sep(p[2], true);
#else
    return !p.empty() && p[0] == '/';
#endif
}

std::string forward_slashes(std::string_view p) {
    std::string out(p);
    for (char& c : out) {
        if (c == '\\') c = '/';
    }
    while (!out.empty() && out.back() == '/') out.pop_back();
    return out;
}

} // namespace excubitor::node_path
