// Domain: update
#include "daily/daily_repositories.hpp"

#include "common/node_path.hpp"

#include <lapilli/fs.hpp>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>
#include <stdexcept>
#include <system_error>

namespace excubitor::daily {
namespace {

using namespace std::chrono_literals;

std::string lower(std::string text) {
    for (auto& c : text) c = static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
    return text;
}

std::optional<std::string> text_of(const Json& object, const char* key) {
    if (!object.is_object()) return std::nullopt;
    const auto found = object.find(key);
    if (found == object.end() || !found->is_string()) return std::nullopt;
    return found->get<std::string>();
}

bool exists(const std::string& path) {
    std::error_code ec;
    return std::filesystem::exists(lapilli::fs::from_utf8(path), ec);
}

std::vector<std::string> string_list(const Json& object, const char* key) {
    std::vector<std::string> out;
    if (!object.is_object()) return out;
    const auto found = object.find(key);
    if (found == object.end() || !found->is_array()) return out;
    for (const auto& item : *found) {
        if (item.is_string()) out.push_back(item.get<std::string>());
    }
    return out;
}

} // namespace

bool contains_path(const std::string& root, const std::string& child) {
    std::string base = node_path::resolve(root);
    std::string target = node_path::resolve(child);
#ifdef _WIN32
    base = lower(base);
    target = lower(target);
    const char separator = '\\';
#else
    const char separator = '/';
#endif
    if (target == base) return true;
    if (!base.empty() && base.back() == separator) return target.compare(0, base.size(), base) == 0;
    return target.size() > base.size() && target.compare(0, base.size(), base) == 0 && target[base.size()] == separator;
}

std::vector<DailyRepository> daily_repositories(const std::string& root, const Json& services, const std::string& self_root) {
    std::vector<DailyRepository> repositories;
    for (const auto& entry : std::filesystem::directory_iterator(lapilli::fs::from_utf8(root))) {
        const std::string name = lapilli::fs::to_utf8(entry.path().filename());
        if (entry.is_symlink() || !entry.is_directory() || name.rfind('.', 0) == 0) continue;
        const auto git = entry.path() / ".git";
        std::error_code ec;
        const auto status = std::filesystem::symlink_status(git, ec);
        if (ec) {
            if (ec == std::errc::no_such_file_or_directory) continue;
            throw std::runtime_error("cannot read " + lapilli::fs::to_utf8(git) + ": " + ec.message());
        }
        if (status.type() != std::filesystem::file_type::directory) continue;
        const std::string canonical = lapilli::fs::to_utf8(std::filesystem::canonical(entry.path()).make_preferred());
        DailyRepository repository;
        repository.path = canonical;
        if (services.is_array()) {
            for (const auto& service : services) {
                std::optional<std::string> cwd = text_of(service, "cwd");
                if (!cwd) {
                    if (const auto compose = text_of(service, "compose_file")) cwd = node_path::dirname(*compose);
                }
                if (cwd && contains_path(canonical, *cwd)) repository.services.push_back(service);
            }
        }
        repositories.push_back(std::move(repository));
    }
    std::stable_sort(repositories.begin(), repositories.end(), [&](const DailyRepository& a, const DailyRepository& b) {
        const bool a_self = contains_path(a.path, self_root);
        const bool b_self = contains_path(b.path, self_root);
        if (a_self != b_self) return !a_self;
        // localeCompare: letters before case, then case.
        const auto la = lower(a.path);
        const auto lb = lower(b.path);
        return la != lb ? la < lb : a.path < b.path;
    });
    return repositories;
}

namespace {

void assert_clean_repository(const std::string& path, const DailyCommand& command) {
    if (!command("git", {"status", "--porcelain", "--untracked-files=normal", "--ignore-submodules=none"}, path, kDefaultCommandTimeout, false)
             .empty()) {
        throw std::runtime_error("local changes: skipped without overwriting");
    }
}

} // namespace

PreparedRepository prepare_repository(const std::string& path, const DailyCommand& command) {
    assert_clean_repository(path, command);
    PreparedRepository prepared;
    prepared.branch = command("git", {"symbolic-ref", "--short", "HEAD"}, path, kDefaultCommandTimeout, false);
    prepared.before = command("git", {"rev-parse", "HEAD"}, path, kDefaultCommandTimeout, false);
    const std::string remote = command("git", {"config", "--get", "branch." + prepared.branch + ".remote"}, path, kDefaultCommandTimeout, false);
    if (remote.empty() || remote == "." || remote.rfind('-', 0) == 0) throw std::runtime_error("no remote tracking branch");
    command("git", {"fetch", "--quiet", "--", remote}, path, 180000ms, false);
    prepared.after = command("git", {"rev-parse", "@{upstream}"}, path, kDefaultCommandTimeout, false);
    try {
        command("git", {"merge-base", "--is-ancestor", prepared.before, prepared.after}, path, kDefaultCommandTimeout, false);
    } catch (const std::exception&) {
        throw std::runtime_error("Local commits are ahead of or diverged from upstream; skipped without overwriting");
    }
    return prepared;
}

void assert_expected_repository(const std::string& path, const std::string& branch, const std::vector<std::string>& hashes,
                                const DailyCommand& command) {
    if (command("git", {"symbolic-ref", "--short", "HEAD"}, path, kDefaultCommandTimeout, false) != branch) {
        throw std::runtime_error("branch changed externally");
    }
    const std::string head = command("git", {"rev-parse", "HEAD"}, path, kDefaultCommandTimeout, false);
    if (std::find(hashes.begin(), hashes.end(), head) == hashes.end()) throw std::runtime_error("HEAD changed externally");
    // A crash between the superproject merge and the submodule update leaves expected pointer
    // differences: ignore only those, then reject edits inside every initialised submodule.
    if (!command("git", {"status", "--porcelain", "--untracked-files=normal", "--ignore-submodules=all"}, path, kDefaultCommandTimeout, false)
             .empty()) {
        throw std::runtime_error("local changes: recovery will not overwrite them");
    }
    command("git",
            {"submodule", "foreach", "--quiet", "--recursive",
             "test -z \"$(git status --porcelain --untracked-files=normal --ignore-submodules=all)\""},
            path, kDefaultCommandTimeout, false);
}

void build_daily_repository(const std::string& path, const Json& services, const DailyCommand& command) {
    std::vector<std::string> dirs;
    std::set<std::string> seen;
    const auto add = [&](const std::string& dir) {
        if (seen.insert(dir).second) dirs.push_back(dir);
    };
    add(path);
    if (services.is_array()) {
        for (const auto& service : services) add(node_path::resolve(text_of(service, "cwd").value_or(path)));
    }
    const std::vector<std::string> initial = dirs;
    for (const auto& dir : initial) {
        if (exists(node_path::join(node_path::join(dir, "frontend"), "package.json"))) add(node_path::join(dir, "frontend"));
    }
    for (const auto& dir : dirs) {
        if (!contains_path(path, dir)) throw std::runtime_error("build directory escaped repository");
        if (!exists(node_path::join(dir, "package.json"))) continue;
        const bool locked = exists(node_path::join(dir, "package-lock.json"));
        std::vector<std::string> args{locked ? "ci" : "install", "--include=dev", "--no-audit", "--no-fund"};
        if (!locked) args.emplace_back("--package-lock=false");
        command("npm", args, dir, 600000ms, true);
    }
    std::set<std::string> commands;
    if (services.is_array()) {
        for (const auto& service : services) {
            if (const auto build = text_of(service, "build_command"); build && !build->empty()) {
                const std::string cwd = node_path::resolve(text_of(service, "cwd").value_or(path));
                const std::string key = cwd + "\n" + *build;
                if (commands.count(key) == 0) command(*build, {}, cwd, 600000ms, true);
                commands.insert(key);
            }
            const auto compose = text_of(service, "compose_file");
            if (text_of(service, "runtime") == std::optional<std::string>("docker-compose") && compose && !compose->empty()) {
                std::vector<std::string> args{"compose", "-f", *compose, "build"};
                for (const auto& name : string_list(service, "services")) args.push_back(name);
                command("docker", args, path, 600000ms, false);
            }
        }
    }
    for (const auto& dir : dirs) {
        const std::string manifest = node_path::join(dir, "package.json");
        if (!exists(manifest)) continue;
        std::ifstream in(lapilli::fs::from_utf8(manifest), std::ios::binary);
        std::stringstream text;
        text << in.rdbuf();
        const Json package = lapilli::json::parse(text.str());
        const auto scripts = package.is_object() ? package.find("scripts") : package.end();
        if (package.is_object() && scripts != package.end() && scripts->is_object()) {
            const auto build = scripts->find("build");
            if (build != scripts->end() && build->is_string() && !build->get<std::string>().empty()) {
                command("npm", {"run", "build"}, dir, 600000ms, true);
            }
        }
    }
}

} // namespace excubitor::daily
