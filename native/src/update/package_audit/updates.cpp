// Domain: update
#include "update/package_audit/updates.hpp"

#include "common/js_object.hpp"
#include "common/json_fields.hpp"
#include "common/node_path.hpp"
#include "common/text_scan.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/js_math.hpp>
#include <lapilli/text.hpp>
#include <lapilli/url.hpp>

#include <algorithm>
#include <filesystem>
#include <regex>
#include <set>
#include <string_view>
#include <utility>

namespace excubitor::package_audit {
namespace {

using fields::text_or_empty;

constexpr std::size_t kMaxManifest = 16u << 20;

/** Major and minor; nullopt for anything but a version (npm may say "git" or "linked"). */
std::optional<std::pair<double, double>> semver_core(const std::optional<std::string>& value) {
    static const std::regex kVersion(R"(v?(\d+)\.(\d+)\.\d+(?:[-+][^\n\r]*)?)");
    std::smatch parts;
    const std::string text = lapilli::text::js_trim(value.value_or(""));
    if (!std::regex_match(text, parts, kVersion)) return std::nullopt;
    return std::pair{lapilli::js_math::js_to_number(parts[1].str()), lapilli::js_math::js_to_number(parts[2].str())};
}

bool exists(const std::string& path) {
    std::error_code ignored;
    return std::filesystem::exists(lapilli::fs::from_utf8(path), ignored);
}

/** \b(node-gyp|node-pre-gyp|prebuild-install|cmake-js|cargo-cp-artifact|napi\s+(?:build|artifacts))\b */
bool builds_native_code(const std::string& script) {
    const std::u16string text = lapilli::text::to_utf16(script);
    for (std::size_t at = 0; at < text.size(); ++at) {
        if (!text_scan::at_boundary(text, at)) continue;
        for (const std::string_view tool : {"node-gyp", "node-pre-gyp", "prebuild-install", "cmake-js", "cargo-cp-artifact"}) {
            if (text_scan::stands_at(text, at, tool) && text_scan::at_boundary(text, at + tool.size())) return true;
        }
        if (!text_scan::stands_at(text, at, "napi")) continue;
        const std::size_t next = text_scan::skip_while(text, at + 4, text_scan::is_space);
        for (const std::string_view command : {"build", "artifacts"}) {
            if (next > at + 4 && text_scan::stands_at(text, next, command) && text_scan::at_boundary(text, next + command.size())) return true;
        }
    }
    return false;
}

Json object_of(const Json& value, const char* key) {
    const Json* const found = fields::member(value, key);
    return found != nullptr && found->is_object() ? *found : Json::object();
}

const char* category_of(bool breaking, bool native) { return native ? "native" : breaking ? "major" : "safe"; }

struct Versions {
    std::optional<std::string> current;
    std::optional<std::string> wanted;
    std::string latest;
};

Json make_update(const char* scope, const std::string& target, const std::vector<std::string>& projects, const std::string& package, const Versions& versions,
                 bool breaking, const NativeDetection& native, const std::optional<std::string>& dependency_type) {
    Json update = Json::object();
    update["scope"] = scope;
    update["target"] = target;
    update["projects"] = projects;
    update["packageName"] = package;
    update["current"] = fields::or_null(versions.current);
    update["wanted"] = fields::or_null(versions.wanted);
    update["latest"] = versions.latest;
    update["category"] = category_of(breaking, native.requires_rebuild);
    update["semverImpact"] = breaking ? "breaking" : "safe";
    update["requiresRebuild"] = native.requires_rebuild;
    update["nativeReasons"] = native.reasons;
    update["dependencyType"] = fields::or_null(dependency_type);
    update["releaseNotes"] = nullptr;
    update["releaseUrl"] = nullptr;
    return update;
}

/** The versions npm tells of; nullopt without a latest one. */
std::optional<Versions> versions_of(const Json& entry) {
    const std::string latest = text_or_empty(entry, "latest");
    if (latest.empty()) return std::nullopt;
    return Versions{fields::text(entry, "current"), fields::text(entry, "wanted"), latest};
}

/** The texts of both lists once, in JavaScript's string order. */
Json sorted_union(const Json& a, const Json& b) {
    std::set<std::string, lapilli::text::JsLess> all;
    for (const Json* list : {&a, &b}) {
        for (const auto& item : *list) all.insert(item.get<std::string>());
    }
    return std::vector<std::string>(all.begin(), all.end());
}

void append_new(Json& list, const Json& more) {
    for (const auto& item : more) {
        if (std::find(list.begin(), list.end(), item) == list.end()) list.push_back(item);
    }
}

/** The items whose `keys` read the same as one item: the first of them, which `merge` tells of the others. */
template <typename Merge>
std::vector<Json> grouped(const Json& items, const std::vector<const char*>& keys, const Merge& merge) {
    std::vector<Json> groups;
    const auto same = [&keys](const Json& a, const Json& b) {
        return std::all_of(keys.begin(), keys.end(), [&](const char* key) { return text_or_empty(a, key) == text_or_empty(b, key); });
    };
    for (const auto& item : items) {
        const auto known = std::find_if(groups.begin(), groups.end(), [&](const Json& group) { return same(group, item); });
        if (known == groups.end()) {
            groups.push_back(item);
        } else {
            merge(*known, item);
        }
    }
    return groups;
}

/** The place of `value` in `names`; behind all of them when it is none. */
std::size_t rank(const std::vector<std::string>& names, const std::string& value) {
    return static_cast<std::size_t>(std::find(names.begin(), names.end(), value) - names.begin());
}

/** By `rank` of `field` in `order`, then by the package's name. */
Json sorted_by(std::vector<Json> items, const char* field, const std::vector<std::string>& order) {
    std::stable_sort(items.begin(), items.end(), [&](const Json& a, const Json& b) {
        const auto left = rank(order, text_or_empty(a, field));
        const auto right = rank(order, text_or_empty(b, field));
        return left != right ? left < right : js::locale_compare(text_or_empty(a, "packageName"), text_or_empty(b, "packageName")) < 0;
    });
    return items;
}

/** An advisory is linked only when it stands on GitHub's own pages. */
std::optional<std::string> trusted_advisory_url(const std::string& value) {
    const auto url = lapilli::url::parse(value);
    if (!url || url->protocol != "https:" || url->hostname != "github.com" || !url->pathname.starts_with("/advisories/")) return std::nullopt;
    return url->href();
}

} // namespace

bool is_breaking_change(const std::optional<std::string>& current, const std::optional<std::string>& latest) {
    const auto from = semver_core(current);
    const auto to = semver_core(latest);
    if (!from || !to || from->first != to->first) return true;
    // 0.x promises nothing across minor versions.
    return from->first == 0 && from->second != to->second;
}

NativeDetection detect_native(const std::optional<std::string>& package_dir) {
    if (!package_dir) return {};
    const auto file = lapilli::fs::read_file(lapilli::fs::from_utf8(node_path::join(*package_dir, "package.json")), kMaxManifest);
    if (file.status != lapilli::fs::ReadStatus::ok) return {};
    Json manifest;
    try {
        manifest = lapilli::json::parse(file.bytes);
    } catch (const lapilli::json::JsonError&) {
        return {};
    }
    std::set<std::string, lapilli::text::JsLess> reasons;
    if (fields::is_true(manifest, "gypfile") || exists(node_path::join(*package_dir, "binding.gyp"))) reasons.insert("binding.gyp");
    if (const Json* const binary = fields::member(manifest, "binary"); binary != nullptr && binary->is_structured()) reasons.insert("binary manifest");
    const Json scripts = object_of(manifest, "scripts");
    for (const auto& [name, script] : scripts.items()) {
        if (script.is_string() && builds_native_code(script.get<std::string>())) reasons.insert(name + " script");
    }
    for (const char* kind : {"dependencies", "optionalDependencies", "devDependencies"}) {
        const Json dependencies = object_of(manifest, kind);
        for (const char* tool : {"@mapbox/node-pre-gyp", "cmake-js", "nan", "node-addon-api", "node-gyp", "prebuild-install"}) {
            if (dependencies.contains(tool)) reasons.insert(std::string("depends on ") + tool);
        }
    }
    return {!reasons.empty(), {reasons.begin(), reasons.end()}};
}

std::string LocalTarget::label() const { return lapilli::text::js_join(projects, ", "); }

std::optional<Json> local_update(const LocalTarget& target, const std::string& package, const Json& entry) {
    const auto versions = versions_of(entry);
    if (!versions) return std::nullopt;
    const std::string location = text_or_empty(entry, "location");
    const auto native = detect_native(node_path::resolve(target.cwd, location.empty() ? "node_modules/" + package : location));
    // `wanted` is the newest version package.json allows.
    return make_update("local", target.label(), target.projects, package, *versions, versions->wanted != versions->latest, native, fields::text(entry, "type"));
}

std::optional<Json> global_update(const std::string& package, const Json& entry, const std::optional<std::string>& global_root) {
    const auto versions = versions_of(entry);
    if (!versions) return std::nullopt;
    const auto native = detect_native(global_root ? std::optional(node_path::join(*global_root, package)) : std::nullopt);
    return make_update("global", "global", {"global"}, package, *versions, is_breaking_change(versions->current, versions->latest), native,
                       fields::text(entry, "type").value_or("cli"));
}

Json cli_update(const std::string& target, const std::string& package, const std::string& current, const std::string& latest, const NativeDetection& native) {
    return make_update("global", target, {"global"}, package, {current, latest, latest}, is_breaking_change(current, latest), native, "cli");
}

Json aggregate_updates(const Json& updates) {
    auto all = grouped(updates, {"scope", "packageName", "current", "wanted", "latest", "category"}, [](Json& known, const Json& more) {
        known["projects"] = sorted_union(known["projects"], more["projects"]);
        known["target"] = lapilli::text::js_join(known["projects"].get<std::vector<std::string>>(), ", ");
        known["nativeReasons"] = sorted_union(known["nativeReasons"], more["nativeReasons"]);
    });
    return sorted_by(std::move(all), "category", {"native", "major", "safe"});
}

std::size_t count_category(const Json& updates, const std::string& category) {
    return static_cast<std::size_t>(std::count_if(updates.begin(), updates.end(), [&](const Json& update) { return update["category"] == category; }));
}

Json vulnerabilities_of(const Json& audit, const std::vector<std::string>& projects) {
    Json out = Json::array();
    const Json found = object_of(audit, "vulnerabilities");
    for (const auto& [name, vulnerability] : found.items()) {
        const Json fix = object_of(vulnerability, "fixAvailable");
        Json item = Json::object();
        item["packageName"] = name;
        item["severity"] = fields::text(vulnerability, "severity").value_or("unknown");
        item["projects"] = projects;
        item["range"] = fields::text(vulnerability, "range").value_or("unknown");
        item["fixVersion"] = fields::or_null(fields::text(fix, "version"));
        item["isBreakingFix"] = fields::is_true(fix, "isSemVerMajor");
        Json titles = Json::array();
        Json urls = Json::array();
        for (const auto& advisory : fields::list(vulnerability, "via")) {
            if (const auto title = fields::text(advisory, "title"); title && !title->empty()) append_new(titles, Json::array({*title}));
            if (const auto url = trusted_advisory_url(text_or_empty(advisory, "url"))) append_new(urls, Json::array({*url}));
        }
        item["advisoryTitles"] = std::move(titles);
        item["advisoryUrls"] = std::move(urls);
        out.push_back(std::move(item));
    }
    return out;
}

Json aggregate_vulnerabilities(const Json& vulnerabilities) {
    auto all = grouped(vulnerabilities, {"packageName", "severity", "range", "fixVersion"}, [](Json& known, const Json& more) {
        known["projects"] = sorted_union(known["projects"], more["projects"]);
        append_new(known["advisoryTitles"], more["advisoryTitles"]);
        append_new(known["advisoryUrls"], more["advisoryUrls"]);
        known["isBreakingFix"] = known["isBreakingFix"].get<bool>() || more["isBreakingFix"].get<bool>();
    });
    return sorted_by(std::move(all), "severity", {"critical", "high", "moderate", "low", "info"});
}

} // namespace excubitor::package_audit
