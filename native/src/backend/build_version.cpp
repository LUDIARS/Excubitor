// Domain: http-api
#include "backend/build_version.hpp"

#include "daily/daily_command.hpp"

#include <lapilli/text.hpp>

#include <chrono>
#include <exception>

namespace excubitor::backend {

using lapilli::Json;

namespace {

constexpr std::chrono::milliseconds kGitTimeout{5000};
constexpr long long kMaxSafeInteger = 9007199254740991;

/** A non-negative whole number written in decimal digits (what a build number is). */
std::optional<long long> build_number(const std::string& text) {
    if (text.empty() || text.size() > 16) return std::nullopt;
    long long value = 0;
    for (const char c : text) {
        if (c < '0' || c > '9') return std::nullopt;
        value = value * 10 + (c - '0');
    }
    return value <= kMaxSafeInteger ? std::optional(value) : std::nullopt;
}

std::optional<long long> env_build_number(const std::string& project_code, const env::Reader& env) {
    std::string key = lapilli::text::ascii_upper(project_code);
    for (char& c : key) {
        if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))) c = '_';
    }
    for (const std::string& name : {key + "_BUILD_NUMBER", key + "_BUILD_VERSION_PATCH", std::string("LUDIARS_BUILD_NUMBER"),
                                    std::string("BUILD_NUMBER")}) {
        const auto raw = env.get(name);
        if (!raw) continue;
        if (const auto value = build_number(lapilli::text::js_trim(*raw))) return value;
    }
    return std::nullopt;
}

} // namespace

std::optional<std::string> run_git(const std::vector<std::string>& args, const std::string& cwd) {
    try {
        return daily::daily_command("git", args, cwd, kGitTimeout, false);
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

Json resolve_build_version(const Json& catalog, const std::string& project_code, const std::string& cwd, const env::Reader& env,
                           const GitRunner& git) {
    const auto versions = catalog.find("project_versions");
    if (versions == catalog.end() || !versions->is_object()) return nullptr;
    const auto base = versions->find(project_code);
    if (base == versions->end() || !base->is_object()) return nullptr;

    const auto env_patch = env_build_number(project_code, env);
    std::optional<long long> git_count;
    if (!env_patch) {
        if (const auto text = git({"rev-list", "--count", "HEAD"}, cwd)) git_count = build_number(*text);
    }
    const auto hash = git({"rev-parse", "--short=12", "HEAD"}, cwd);
    const long long patch = env_patch ? *env_patch : git_count.value_or(0);

    Json info = Json::object();
    info["project_code"] = project_code;
    info["major"] = base->value("major", Json(0));
    info["minor"] = base->value("minor", Json(0));
    info["patch"] = patch;
    info["version"] = lapilli::json::stringify(info["major"]) + "." + lapilli::json::stringify(info["minor"]) + "." + std::to_string(patch);
    info["patch_source"] = env_patch ? "env" : git_count ? "git" : "fallback";
    info["git_hash"] = hash && !hash->empty() ? Json(*hash) : Json(nullptr);
    return info;
}

std::string runtime_version_of(const Json& build_version) {
    if (!build_version.is_object()) return "0.0.0+unversioned";
    const auto version = build_version.find("version");
    return version != build_version.end() && version->is_string() ? version->get<std::string>() : "0.0.0+unversioned";
}

} // namespace excubitor::backend
