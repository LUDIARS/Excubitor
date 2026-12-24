// Domain: update
#include "update/checkout.hpp"

#include "common/json_fields.hpp"
#include "common/node_path.hpp"
#include "monitor/periodic.hpp"
#include "process/exec_capture.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/text.hpp>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <map>

namespace excubitor::update {
namespace {

using fields::or_null;

bool exists(const std::string& path) {
    std::error_code ec;
    return std::filesystem::exists(lapilli::fs::from_utf8(path), ec);
}

/** parseInt(text, 10), 0 when it is none. */
long long count_of(const std::string& text) { return std::strtoll(text.c_str(), nullptr, 10); }

std::vector<std::string> split_lines(const std::string& text) {
    auto lines = lapilli::text::js_split(text, "\n");
    for (auto& line : lines) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
    }
    return lines;
}

} // namespace

std::optional<std::string> repo_dir_of(const Json& service) {
    const std::string cwd = fields::text_or_empty(service, "cwd");
    if (!cwd.empty()) return cwd;
    const std::string compose = fields::text_or_empty(service, "compose_file");
    if (!compose.empty()) return node_path::dirname(compose);
    return std::nullopt;
}

std::optional<std::string> find_git_root(const std::string& dir, const std::optional<std::string>& workspace_root) {
    // Higher up is the workspace's own checkout, which is another repository.
    constexpr int kMaxDepth = 2;
    const std::string stop = workspace_root && !workspace_root->empty() ? node_path::resolve(*workspace_root) : "";
    std::string current = node_path::resolve(dir);
    for (int depth = 0; depth <= kMaxDepth; ++depth) {
        if (!stop.empty() && current == stop) return std::nullopt;
        if (exists(node_path::join(current, ".git"))) return current;
        const std::string parent = node_path::dirname(current);
        if (parent == current) return std::nullopt;
        current = parent;
    }
    return std::nullopt;
}

CheckoutRoot resolve_checkout_root(const std::optional<std::string>& work_dir, const std::optional<std::string>& workspace_root) {
    if (!work_dir || work_dir->empty()) return {std::nullopt, "no_repo"};
    if (!exists(*work_dir)) return {work_dir, "dir_missing"};
    auto root = find_git_root(*work_dir, workspace_root);
    if (!root) return {work_dir, "not_git"};
    return {std::move(root), std::nullopt};
}

Json UpdateStatus::to_json() const {
    Json out = Json::object();
    out["code"] = code;
    out["repoDir"] = or_null(repo_dir);
    out["branch"] = or_null(branch);
    out["behind"] = behind;
    out["ahead"] = ahead;
    out["dirty"] = dirty;
    out["available"] = behind > 0;
    out["note"] = or_null(note);
    out["fetched"] = fetched;
    return out;
}

std::vector<std::string> dirty_status_args() { return {"status", "--porcelain", "--ignore-submodules=dirty"}; }

UpdateStatus Checkouts::check(const Json& service, bool fetch, const std::atomic<bool>* cancel) const {
    const auto git = [cancel](const std::vector<std::string>& args, const std::string& cwd, int seconds = 5) {
        return process::safe_exec("git", args, cwd, std::chrono::seconds(seconds), cancel);
    };
    UpdateStatus status;
    status.code = fields::text_or_empty(service, "code");
    const auto checkout = resolve_checkout_root(repo_dir_of(service), workspace_root_);
    status.repo_dir = checkout.repo_dir;
    status.note = checkout.note;
    if (checkout.note) return status;
    const std::string& dir = *checkout.repo_dir;
    const std::string branch = lapilli::text::js_trim(git({"rev-parse", "--abbrev-ref", "HEAD"}, dir).value_or(""));
    if (branch.empty()) {
        status.note = "no_branch";
        return status;
    }
    status.branch = branch;
    if (fetch) {
        status.fetched = git({"fetch", "--quiet", "origin", branch}, dir, 30).has_value();
        if (!status.fetched) status.note = "fetch_failed";
    }
    const auto changes = git(dirty_status_args(), dir);
    status.dirty = changes && !changes->empty();
    // An answer that did not come is not "nothing changed".
    if (!changes && !status.note) status.note = "git_failed";
    // Without origin/<branch> (a branch never pushed) there is nothing to be behind of.
    const auto counts = git({"rev-list", "--left-right", "--count", "HEAD...origin/" + branch}, dir);
    if (counts && !counts->empty()) {
        const std::string text = lapilli::text::js_trim(*counts);
        const auto gap = text.find_first_of(" \t");
        status.ahead = count_of(text);
        status.behind = gap == std::string::npos ? 0 : count_of(text.substr(gap));
    } else if (!status.note) status.note = "no_upstream";
    return status;
}

std::vector<UpdateStatus> Checkouts::check_all(const Json& catalog, bool fetch, const std::atomic<bool>* cancel) const {
    const Json& services = fields::list(catalog, "services");
    // Services that share a folder (backend and frontend) are read once.
    std::map<std::string, std::size_t> slot_by_dir;
    std::vector<const Json*> first;
    std::vector<std::size_t> slot_of;
    for (const Json& service : services) {
        const auto dir = repo_dir_of(service);
        const auto known = dir ? slot_by_dir.find(*dir) : slot_by_dir.end();
        if (known != slot_by_dir.end()) {
            slot_of.push_back(known->second);
            continue;
        }
        if (dir) slot_by_dir[*dir] = first.size();
        slot_of.push_back(first.size());
        first.push_back(&service);
    }
    std::vector<UpdateStatus> read(first.size());
    monitor::for_each_limited(first.size(), 2, [&](std::size_t index) {
        if (cancel != nullptr && *cancel) return;
        read[index] = check(*first[index], fetch, cancel);
    });
    std::vector<UpdateStatus> out;
    for (std::size_t i = 0; i < slot_of.size(); ++i) {
        out.push_back(read[slot_of[i]]);
        out.back().code = fields::text_or_empty(services[i], "code");
    }
    return out;
}

Json Checkouts::recent_commits(const Json& service, long long limit) const {
    Json commits = Json::array();
    const auto without = [](const std::string& note) { return Json{{"commits", Json::array()}, {"note", note}}; };
    const auto checkout = resolve_checkout_root(repo_dir_of(service), workspace_root_);
    if (checkout.note) return without(*checkout.note);
    // Control characters keep a subject's own punctuation apart from the separators.
    const auto out = process::safe_exec("git", {"log", "-n", std::to_string(std::clamp(limit, 1LL, 50LL)),
                                                "--pretty=format:%h\x1f%s\x1f%an\x1f%cI\x1f%cr\x1e"}, *checkout.repo_dir);
    if (!out) return without("git_failed");
    for (const auto& record : lapilli::text::js_split(*out, "\x1e")) {
        const std::string text = lapilli::text::js_trim_start(record);
        if (text.empty()) continue;
        auto parts = lapilli::text::js_split(text, "\x1f");
        if (parts[0].empty()) continue;
        parts.resize(5);
        commits.push_back(Json{{"hash", parts[0]}, {"subject", parts[1]}, {"author", parts[2]}, {"date", parts[3]}, {"relative", parts[4]}});
    }
    return Json{{"commits", std::move(commits)}};
}

Json parse_branch_list(const std::string& local, const std::string& remote, const std::optional<std::string>& current) {
    Json out = Json::array();
    for (const auto& line : split_lines(local)) {
        std::string name = lapilli::text::js_trim(line);
        if (line.rfind("* ", 0) == 0) name = lapilli::text::js_trim(line.substr(1));
        if (name.empty() || name[0] == '(') continue;  // "(HEAD detached at ...)"
        out.push_back(Json{{"name", name}, {"current", current && name == *current}, {"remote", false}});
    }
    for (const auto& line : split_lines(remote)) {
        const std::string name = lapilli::text::js_trim(line);
        if (name.empty() || name.find("->") != std::string::npos) continue;  // "origin/HEAD -> origin/main"
        out.push_back(Json{{"name", name}, {"current", false}, {"remote", true}});
    }
    return out;
}

Json Checkouts::branch_status(const Json& service) const {
    const auto checkout = resolve_checkout_root(repo_dir_of(service), workspace_root_);
    UpdateStatus status;
    Json branches = Json::array();
    if (checkout.note) status.note = checkout.note;
    else {
        status = check(service, false);
        const auto refs = [&](const char* prefix) {
            const auto names = process::safe_exec("git", {"for-each-ref", "--format=%(refname:short)", prefix}, *checkout.repo_dir);
            if (!names) status.note = "git_failed";
            return names.value_or("");
        };
        branches = parse_branch_list(refs("refs/heads"), refs("refs/remotes/origin"), status.branch);
    }
    Json out = Json::object();
    out["code"] = fields::text_or_empty(service, "code");
    out["repoDir"] = or_null(checkout.repo_dir);
    out["current"] = or_null(status.branch);
    out["dirty"] = status.dirty;
    out["ahead"] = status.ahead;
    out["behind"] = status.behind;
    out["branches"] = std::move(branches);
    out["note"] = or_null(status.note);
    return out;
}

} // namespace excubitor::update
