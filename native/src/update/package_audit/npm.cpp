// Domain: update
#include "update/package_audit/npm.hpp"

#include "common/js_object.hpp"
#include "common/json_fields.hpp"
#include "common/node_path.hpp"
#include "common/text_scan.hpp"
#include "secrets/config_paths.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/text.hpp>

#include <algorithm>
#include <filesystem>
#include <stdexcept>
#include <string_view>

namespace excubitor::package_audit {
namespace {

using View = std::u16string_view;

#ifdef _WIN32
constexpr char kPathSeparator = ';';
constexpr const char* kNodeName = "node.exe";
#else
constexpr char kPathSeparator = ':';
constexpr const char* kNodeName = "node";
#endif

bool is_file(const std::string& path) {
    std::error_code ignored;
    return std::filesystem::is_regular_file(lapilli::fs::from_utf8(path), ignored);
}

/** process.execPath of the node that PATH names. */
std::string find_node(const env::Reader& env) {
    for (std::string folder : lapilli::text::split(env.get("PATH").value_or(""), kPathSeparator)) {
        std::erase(folder, '"');
        if (folder.empty()) continue;
        const std::string candidate = node_path::join(node_path::resolve(folder), kNodeName);
        if (!is_file(candidate)) continue;
        std::error_code failed;
        const auto real = std::filesystem::canonical(lapilli::fs::from_utf8(candidate), failed);
        return failed ? candidate : lapilli::fs::to_utf8(real);
    }
    throw std::runtime_error("node was not found on PATH; npm needs it");
}

std::string find_npm_cli(const env::Reader& env, const std::string& node) {
    const std::string node_dir = node_path::dirname(node);
    const auto below = [](std::string base) {
        for (const char* part : {"node_modules", "npm", "bin", "npm-cli.js"}) base = node_path::join(base, part);
        return base;
    };
    for (const auto& candidate : {env.get("EXCUBITOR_NPM_CLI").value_or(""), env.get("npm_execpath").value_or(""), below(node_dir),
                                  below(node_path::join(node_path::dirname(node_dir), "lib"))}) {
        if (lapilli::text::js_trim(candidate).empty()) continue;
        std::string path = node_path::resolve(candidate);
        if (std::filesystem::exists(lapilli::fs::from_utf8(path))) return path;
    }
    throw std::runtime_error("npm CLI entrypoint not found; set EXCUBITOR_NPM_CLI to npm-cli.js");
}

void replace_all(std::string& text, const std::string& what, const std::string& with) {
    for (std::size_t at = text.find(what); at != std::string::npos; at = text.find(what, at + with.size())) text.replace(at, what.size(), with);
}

/** \b(?:_authToken|npm_token|password|authorization)\s*[:=]\s*\S+ */
std::optional<text_scan::Match> credential(View text, std::size_t at) {
    if (!text_scan::at_boundary(text, at)) return std::nullopt;
    for (const std::string_view word : {"_authToken", "npm_token", "password", "authorization"}) {
        if (!text_scan::stands_at(text, at, word)) continue;
        std::size_t next = text_scan::skip_while(text, at + word.size(), text_scan::is_space);
        if (next >= text.size() || (text[next] != u':' && text[next] != u'=')) return std::nullopt;
        next = text_scan::skip_while(text, next + 1, text_scan::is_space);
        const std::size_t end = text_scan::skip_while(text, next, [](char16_t unit) { return !text_scan::is_space(unit); });
        return end == next ? std::nullopt : std::optional(text_scan::Match{end, u"[redacted]"});
    }
    return std::nullopt;
}

std::optional<text_scan::Match> web_address(View text, std::size_t at) {
    const std::size_t start = text_scan::stands_at(text, at, "https://") ? at + 8 : text_scan::stands_at(text, at, "http://") ? at + 7 : at;
    const std::size_t end = text_scan::skip_while(text, start, [](char16_t unit) { return !text_scan::is_space(unit) && View(u"\"'<>").find(unit) == View::npos; });
    return start == at || end == start ? std::nullopt : std::optional(text_scan::Match{end, u"[url]"});
}

NpmAnswer failure(const char* code, const process::ExecResult& result, const char* what, const std::string& cwd, const std::string& home) {
    std::string message = lapilli::text::js_trim(result.stderr_text);
    if (message.empty()) message = std::string(what) + " exited " + (result.code ? std::to_string(*result.code) : "null");
    return {std::nullopt, code, sanitize_diagnostic(message, cwd, home)};
}

} // namespace

std::string sanitize_diagnostic(const std::string& message, const std::string& cwd, const std::string& home) {
    std::string text = message;
    for (const auto& [path, label] : {std::pair<std::string, std::string>{cwd, "[audit-target]"}, {home, "[home]"}}) {
        if (path.empty()) continue;
        replace_all(text, path, label);
        std::string slashes = path;
        std::replace(slashes.begin(), slashes.end(), '\\', '/');
        replace_all(text, slashes, label);
    }
    return lapilli::text::to_utf8(text_scan::replace_all(text_scan::replace_all(lapilli::text::to_utf16(text), credential), web_address));
}

Npm::Npm(const env::Reader& env, std::chrono::milliseconds timeout, process::ExecCapture exec)
    : node_(find_node(env)), cli_(find_npm_cli(env, node_)), home_(secrets::home_dir(env)), timeout_(timeout), exec_(std::move(exec)) {}

process::ExecResult Npm::run(const std::string& cwd, std::vector<std::string> args) const {
    args.insert(args.begin(), cli_);
    return exec_(node_, args, cwd, timeout_, false);
}

NpmAnswer Npm::json(const std::string& cwd, std::vector<std::string> args, bool one_is_fine) const {
    const auto result = run(cwd, std::move(args));
    if (!result.code || (*result.code != 0 && !(one_is_fine && *result.code == 1))) return failure("npm_command_failed", result, "npm", cwd, home_);
    const std::string text = lapilli::text::js_trim(result.stdout_text);
    try {
        Json value = lapilli::json::parse(text.empty() ? "{}" : text);
        js::order_keys(value);
        return {std::move(value), {}, {}};
    } catch (const lapilli::json::JsonError&) {
        return {std::nullopt, "npm_json_invalid", "npm did not answer with valid JSON"};
    }
}

NpmAnswer Npm::outdated(const std::string& cwd, bool global) const {
    std::vector<std::string> args{"outdated", "--json"};
    if (global) args.insert(args.end(), {"--global", "--depth=0"});
    return json(cwd, std::move(args), true);
}

NpmAnswer Npm::audit(const std::string& cwd) const { return json(cwd, {"audit", "--json"}, true); }

NpmAnswer Npm::global_packages(const std::string& cwd) const {
    NpmAnswer answer = json(cwd, {"ls", "--global", "--depth=0", "--json"}, true);
    if (!answer.value) return answer;
    Json packages = Json::object();
    if (const Json* const found = fields::member(*answer.value, "dependencies"); found != nullptr && found->is_object()) {
        for (const auto& [name, dependency] : found->items()) {
            Json item = Json::object();
            item["version"] = fields::or_null(fields::text(dependency, "version"));
            item["resolved"] = fields::or_null(fields::text(dependency, "resolved"));
            packages[name] = std::move(item);
        }
    }
    answer.value = std::move(packages);
    return answer;
}

NpmAnswer Npm::global_root(const std::string& cwd) const {
    const auto result = run(cwd, {"root", "--global"});
    const std::string folder = lapilli::text::js_trim(result.stdout_text);
    if (!result.ok || folder.empty()) return failure("npm_global_root_failed", result, "npm root", cwd, home_);
    return {Json(node_path::resolve(folder)), {}, {}};
}

NpmAnswer Npm::latest_version(const std::string& cwd, const std::string& package) const { return json(cwd, {"view", package, "version", "--json"}, false); }

NpmAnswer Npm::metadata(const std::string& cwd, const std::string& package, const std::string& version) const {
    // With one field alone npm prints its bare value; the second one makes it an object.
    return json(cwd, {"view", package + "@" + version, "repository", "homepage", "--json"}, false);
}

} // namespace excubitor::package_audit
