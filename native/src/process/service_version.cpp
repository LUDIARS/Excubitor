// Domain: service-startup
#include "process/service_version.hpp"

#include "common/node_path.hpp"
#include "process/git_head.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/text.hpp>

namespace excubitor::process {

namespace {

constexpr std::size_t kMaxPackageJsonBytes = 16u << 20;

std::optional<std::string> non_empty_string(const Json& service, const char* key) {
    const auto found = service.find(key);
    if (found == service.end() || !found->is_string() || found->get_ref<const std::string&>().empty()) {
        return std::nullopt;
    }
    return found->get<std::string>();
}

/** readPackageVersion(cwd): package.json's `version` (any JSON value), or null. */
Json package_version(const std::string& cwd) {
    const auto read = lapilli::fs::read_file(lapilli::fs::from_utf8(node_path::resolve(cwd, "package.json")),
                                             kMaxPackageJsonBytes);
    if (read.status != lapilli::fs::ReadStatus::ok) return nullptr;
    const std::string text = lapilli::text::sanitize_utf8(read.bytes);
    if (text.rfind("\xEF\xBB\xBF", 0) == 0) return nullptr;  // JSON.parse refuses a BOM
    const auto parsed = lapilli::json::try_parse(text);
    if (!parsed || !parsed->is_object()) return nullptr;
    const auto version = parsed->find("version");
    return version == parsed->end() ? Json() : *version;
}

bool is_version_breaker(char32_t cp) {
    return cp <= 0x1F || (cp >= 0x7F && cp <= 0x9F) || cp == 0x2028 || cp == 0x2029;
}

} // namespace

std::optional<std::string> version_directory(const Json& service) {
    if (auto cwd = non_empty_string(service, "cwd")) return cwd;
    for (const char* key : {"compose_file", "exec", "start_script"}) {
        if (auto path = non_empty_string(service, key)) return node_path::dirname(*path);
    }
    return std::nullopt;
}

std::optional<std::string> normalized_version_component(const Json& value) {
    if (!value.is_string()) return std::nullopt;
    const std::string trimmed = lapilli::text::js_trim(value.get_ref<const std::string&>());
    if (trimmed.empty()) return std::nullopt;
    for (char16_t unit : lapilli::text::to_utf16(trimmed)) {
        if (is_version_breaker(unit)) return std::nullopt;
    }
    return trimmed;
}

std::string service_runtime_version(const Json& service) {
    const auto cwd = version_directory(service);
    if (!cwd) return "0.0.0+unversioned";
    if (auto version = normalized_version_component(package_version(*cwd))) return *version;
    if (const auto hash = read_head_hash(*cwd)) {
        if (auto normalized = normalized_version_component(Json(*hash))) return "0.0.0+" + *normalized;
    }
    return "0.0.0+unversioned";
}

} // namespace excubitor::process
