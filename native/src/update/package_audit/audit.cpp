// Domain: update
#include "update/package_audit/audit.hpp"

#include "catalog/zod.hpp"
#include "common/js_object.hpp"
#include "common/json_fields.hpp"
#include "common/node_path.hpp"
#include "common/text_scan.hpp"
#include "monitor/periodic.hpp"
#include "update/checkout.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/text.hpp>

#include <algorithm>
#include <filesystem>
#include <stdexcept>

namespace excubitor::package_audit {
namespace {

using fields::text_or_empty;

struct Part {
    Json updates = Json::array();
    Json vulnerabilities = Json::array();
    Json global_cli = Json::array();
    Json issues = Json::array();
    std::size_t local_targets = 0;
    std::size_t global_packages = 0;

    void issue(const char* scope, const std::string& target, const std::string& code, const std::string& message) {
        Json told = Json::object();
        told["scope"] = scope;
        told["target"] = target;
        told["code"] = code;
        told["message"] = message;
        issues.push_back(std::move(told));
    }
    /** The answer's value; an issue and {} when npm failed. */
    Json value_or_issue(NpmAnswer answer, const char* scope, const std::string& target) {
        if (answer.value) return std::move(*answer.value);
        issue(scope, target, answer.code, answer.message);
        return Json::object();
    }
    void add(Part more) {
        for (const auto& [all, list] : {std::pair{&updates, &more.updates}, {&vulnerabilities, &more.vulnerabilities}, {&global_cli, &more.global_cli}, {&issues, &more.issues}}) {
            for (auto& item : *list) all->push_back(std::move(item));
        }
        local_targets += more.local_targets;
        global_packages += more.global_packages;
    }
};

bool has_file(const std::string& folder, const char* name) {
    std::error_code ignored;
    return std::filesystem::exists(lapilli::fs::from_utf8(node_path::join(folder, name)), ignored);
}

Part audit_target(const Npm& npm, const LocalTarget& target) {
    const bool locked = has_file(target.cwd, "package-lock.json");
    NpmAnswer outdated;
    NpmAnswer audit;
    monitor::for_each_limited(locked ? 2 : 1, 2, [&](std::size_t which) { (which == 0 ? outdated : audit) = which == 0 ? npm.outdated(target.cwd, false) : npm.audit(target.cwd); });
    Part part;
    const Json entries = part.value_or_issue(std::move(outdated), "local", target.label());
    if (entries.is_object()) {
        for (const auto& [name, entry] : entries.items()) {
            if (auto update = local_update(target, name, entry)) part.updates.push_back(std::move(*update));
        }
    }
    if (!locked) {
        part.issue("local", target.label(), "npm_audit_lock_missing", "package-lock.json is missing; npm audit was not run");
    } else if (audit.value) {
        part.vulnerabilities = vulnerabilities_of(*audit.value, target.projects);
    } else {
        part.issue("local", target.label(), audit.code, audit.message);
    }
    return part;
}

/** In catalog order, whichever target npm answers first. */
Part audit_local(const Npm& npm, const AuditOptions& options) {
    const auto targets = targets_of(options.catalog, options.cwd);
    std::vector<Part> parts(targets.size());
    monitor::for_each_limited(targets.size(), std::max<std::size_t>(1, options.concurrency), [&](std::size_t i) { parts[i] = audit_target(npm, targets[i]); });
    Part all;
    for (auto& part : parts) all.add(std::move(part));
    all.local_targets = targets.size();
    return all;
}

#ifdef _WIN32
bool is_plain_word(const std::string& text, const char* more) {
    return !text.empty() && std::all_of(text.begin(), text.end(), [more](char c) {
        return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || std::string_view(more).find(c) != std::string_view::npos;
    });
}
#endif

/** npm's list alone does not prove that a CLI starts: it is asked itself. */
std::optional<std::string> installed_version(const Json& target, const AuditOptions& options) {
    const std::string command = target["command"].get<std::string>();
    const auto args = target["version_args"].get<std::vector<std::string>>();
    auto result = options.exec(command, args, options.cwd, options.timeout, false);
#ifdef _WIN32
    // npm's global programs are .cmd shims, which run through cmd.exe: only for words that mean nothing to it.
    const bool plain = is_plain_word(command, "_.-") && std::all_of(args.begin(), args.end(), [](const std::string& argument) { return is_plain_word(argument, "_./:@=+-"); });
    if (!result.ok && plain) result = options.exec(command + ".cmd", args, options.cwd, options.timeout, false);
#endif
    return result.ok ? version_in(result.stdout_text + "\n" + result.stderr_text) : std::nullopt;
}

std::optional<std::string> workspace_version(const std::string& path, const std::string& cwd) {
    const auto file = lapilli::fs::read_file(lapilli::fs::from_utf8(node_path::resolve(cwd, path)), 16u << 20);
    if (file.status != lapilli::fs::ReadStatus::ok) return std::nullopt;
    try {
        return fields::text(lapilli::json::parse(file.bytes), "version");
    } catch (const lapilli::json::JsonError&) {
        return std::nullopt;
    }
}

std::optional<std::string> latest_version(const Json& target, const Json& outdated, const Npm& npm, const std::string& cwd) {
    const std::string package = text_or_empty(target, "npm_package");
    if (const Json* const entry = package.empty() ? nullptr : fields::member(outdated, package.c_str())) {
        if (const auto latest = text_or_empty(*entry, "latest"); !latest.empty()) return latest;
    }
    if (const auto path = text_or_empty(target, "workspace_package"); !path.empty()) {
        if (const auto latest = workspace_version(path, cwd).value_or(""); !latest.empty()) return latest;
    }
    if (package.empty()) return std::nullopt;
    const auto answer = npm.latest_version(cwd, package);
    return answer.value && answer.value->is_string() ? std::optional(answer.value->get<std::string>()) : std::nullopt;
}

/** {id, command, packageName, current, latest, status, source} */
Json inspect_cli(const Json& target, const Json& installed, const Json& outdated, const Npm& npm, const AuditOptions& options) {
    const auto package = fields::text(target, "npm_package");
    const auto current = installed_version(target, options);
    const auto latest = current ? latest_version(target, outdated, npm, options.cwd) : std::nullopt;
    Json cli = Json::object();
    cli["id"] = target["id"];
    cli["command"] = target["command"];
    cli["packageName"] = fields::or_null(package);
    cli["current"] = fields::or_null(current);
    cli["latest"] = fields::or_null(latest);
    cli["status"] = !current ? "missing" : !latest ? "unverifiable" : current == latest ? "current" : "outdated";
    cli["source"] = !current ? "missing" : package && installed.contains(*package) ? "npm-global" : "command";
    return cli;
}

/** The update of a CLI npm said nothing about (one from the workspace, or another npm folder). */
void add_cli_update(Part& part, const Json& target, const Json& cli, const std::string& cwd) {
    const std::string id = target["id"].get<std::string>();
    const std::string package = fields::text(cli, "packageName").value_or(id);
    const auto listed = std::any_of(part.updates.begin(), part.updates.end(), [&package](const Json& update) { return update["packageName"] == package; });
    if (cli["status"] != "outdated" || listed) return;
    const std::string manifest = text_or_empty(target, "workspace_package");
    const auto native = manifest.empty() ? NativeDetection{} : detect_native(node_path::dirname(node_path::resolve(cwd, manifest)));
    part.updates.push_back(cli_update(id, package, cli["current"].get<std::string>(), cli["latest"].get<std::string>(), native));
}

Part audit_global(const Npm& npm, const AuditOptions& options) {
    NpmAnswer installed_answer;
    NpmAnswer outdated_answer;
    NpmAnswer root_answer;
    monitor::for_each_limited(3, 3, [&](std::size_t which) {
        if (which == 0) installed_answer = npm.global_packages(options.cwd);
        if (which == 1) outdated_answer = npm.outdated(options.cwd, true);
        if (which == 2) root_answer = npm.global_root(options.cwd);
    });
    Part part;
    const Json installed = part.value_or_issue(std::move(installed_answer), "global", "npm-global");
    const Json outdated = part.value_or_issue(std::move(outdated_answer), "global", "npm-global");
    const Json root = part.value_or_issue(std::move(root_answer), "global", "npm-global");
    part.global_packages = installed.size();

    const Json& declared = options.config["global_cli"];
    const bool all_listed = options.config["include_unlisted_npm_globals"].get<bool>();
    if (outdated.is_object()) {
        for (const auto& [name, entry] : outdated.items()) {
            const auto is_this = [&name = name](const Json& target) { return text_or_empty(target, "npm_package") == name; };
            if (!all_listed && std::none_of(declared.begin(), declared.end(), is_this)) continue;
            if (auto update = global_update(name, entry, root.is_string() ? std::optional(root.get<std::string>()) : std::nullopt)) part.updates.push_back(std::move(*update));
        }
    }
    for (const auto& target : declared) {
        Json cli = inspect_cli(target, installed, outdated, npm, options);
        if (cli["status"] == "missing" && target["required"].get<bool>()) {
            part.issue("global", target["id"].get<std::string>(), "required_cli_missing", target["command"].get<std::string>() + " is not installed");
        } else if (cli["status"] == "unverifiable") {
            part.issue("global", target["id"].get<std::string>(), "cli_version_unverifiable", "current or latest version is unavailable");
        }
        add_cli_update(part, target, cli, options.cwd);
        part.global_cli.push_back(std::move(cli));
    }
    return part;
}

} // namespace

Json parse_config(const Json& runtime_config) {
    using namespace zod;
    const auto shell_free = [](const char* message) {
        return refined(string({.min = 1}), [](const Json& value) { return value.get<std::string>().find_first_of("\r\n&|<>^%!\"()") == std::string::npos; }, message);
    };
    const auto cli = refined(object({
                                 {"id", string({.min = 1})},
                                 {"command", shell_free("global CLI command must not contain shell metacharacters")},
                                 {"npm_package", optional(string({.min = 1}))},
                                 {"workspace_package", optional(string({.min = 1}))},
                                 {"version_args", with_default(array(shell_free("global CLI version argument must not contain shell metacharacters")), Json::array({"--version"}))},
                                 {"required", with_default(boolean(), true)},
                             }),
                             [](const Json& target) { return target.contains("npm_package") || target.contains("workspace_package"); },
                             "global CLI requires npm_package or workspace_package");
    const auto notes = object({{"enabled", with_default(boolean(), true)}, {"max_packages", with_default(number({.integer = true, .nonnegative = true}), 40)}});
    const auto schema = object({{"include_unlisted_npm_globals", with_default(boolean(), true)},
                                {"global_cli", with_default(array(cli), Json::array())},
                                {"release_notes", with_default(notes, Json::object())}});
    const Json* const section = fields::member(runtime_config, "package_audit");
    Context context;
    auto config = safe_parse(*schema, section == nullptr ? Json::object() : *section, context);
    if (!config) throw std::runtime_error("package_audit in the runtime config: " + context.first_issue().value_or("invalid"));
    return std::move(*config);
}

std::vector<LocalTarget> targets_of(const Json& catalog, const std::string& cwd) {
    std::vector<LocalTarget> targets;
    for (const auto& service : fields::list(catalog, "services")) {
        const auto repo = update::repo_dir_of(service);
        if (!repo) continue;
        const std::string dir = node_path::resolve(cwd, *repo);
        if (!has_file(dir, "package.json")) continue;
        auto target = std::find_if(targets.begin(), targets.end(), [&dir](const LocalTarget& known) { return known.cwd == dir; });
        if (target == targets.end()) target = targets.insert(target, LocalTarget{dir, {}});
        const std::string project = fields::text(service, "project_code").value_or(text_or_empty(service, "code"));
        if (std::find(target->projects.begin(), target->projects.end(), project) == target->projects.end()) target->projects.push_back(project);
    }
    std::stable_sort(targets.begin(), targets.end(), [](const LocalTarget& a, const LocalTarget& b) { return js::locale_compare(a.cwd, b.cwd) < 0; });
    return targets;
}

std::optional<std::string> version_in(const std::string& output) {
    const std::u16string text = lapilli::text::to_utf16(output);
    const auto digits = [&text](std::size_t at) { return text_scan::skip_while(text, at, text_scan::is_digit); };
    for (std::size_t start = 0; start < text.size(); ++start) {
        if (!text_scan::at_boundary(text, start)) continue;
        const std::size_t first = text[start] == u'v' ? start + 1 : start;
        std::size_t end = digits(first);
        bool complete = end > first;
        for (int more = 0; complete && more < 2; ++more) {
            const std::size_t next = end + 1;
            complete = end < text.size() && text[end] == u'.' && digits(next) > next;
            if (complete) end = digits(next);
        }
        if (!complete) continue;
        const std::size_t tag = text_scan::skip_while(text, end + 1, [](char16_t unit) { return (text_scan::is_word(unit) && unit != u'_') || unit == u'.' || unit == u'-'; });
        if (end < text.size() && text[end] == u'-' && tag > end + 1) end = tag;
        return lapilli::text::to_utf8(std::u16string_view(text).substr(first, end - first));
    }
    return std::nullopt;
}

Json audit_packages(const AuditOptions& options) {
    const Npm npm(*options.env, options.timeout, options.exec);
    Part local;
    Part global;
    monitor::for_each_limited(2, 2, [&](std::size_t which) {
        if (which == 0 && options.local) local = audit_local(npm, options);
        if (which == 1 && options.global) global = audit_global(npm, options);
    });
    local.add(std::move(global));
    Json updates = aggregate_updates(local.updates);
    const Json& notes = options.config["release_notes"];
    if (options.release_notes && notes["enabled"].get<bool>() && !updates.empty()) {
        ReleaseNoteOptions wanted;
        wanted.cwd = options.cwd;
        wanted.max_packages = notes["max_packages"].get<std::size_t>();
        wanted.github_token = lapilli::text::js_trim(options.env->get("GITHUB_TOKEN").value_or(""));
        wanted.fetch = options.fetch;
        for (auto& issue : add_release_notes(updates, npm, wanted)) local.issues.push_back(std::move(issue));
    }
    Json vulnerabilities = aggregate_vulnerabilities(local.vulnerabilities);
    std::vector<Json> clis = local.global_cli.get<std::vector<Json>>();
    std::stable_sort(clis.begin(), clis.end(), [](const Json& a, const Json& b) { return js::locale_compare(text_or_empty(a, "id"), text_or_empty(b, "id")) < 0; });

    Json report = Json::object();
    report["capturedAt"] = options.captured_at;
    Json& summary = report["summary"] = Json::object();
    for (const char* category : {"safe", "major", "native"}) summary[category] = count_category(updates, category);
    summary["total"] = updates.size();
    summary["localTargets"] = local.local_targets;
    summary["globalPackages"] = local.global_packages;
    summary["vulnerabilities"] = vulnerabilities.size();
    summary["issues"] = local.issues.size();
    report["updates"] = std::move(updates);
    report["vulnerabilities"] = std::move(vulnerabilities);
    report["globalCli"] = std::move(clis);
    report["issues"] = std::move(local.issues);
    return report;
}

} // namespace excubitor::package_audit
