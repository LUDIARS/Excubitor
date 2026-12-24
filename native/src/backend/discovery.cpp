// Domain: http-api
// @spec Server installation candidates
#include "backend/discovery.hpp"

#include "common/js_object.hpp"
#include "common/json_fields.hpp"
#include "common/node_path.hpp"
#include "process/exec_capture.hpp"
#include "update/checkout.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/text.hpp>

#include <algorithm>
#include <filesystem>
#include <set>

namespace excubitor::backend {
namespace {

using lapilli::Json;

bool exists(const std::string& path) {
    std::error_code ec;
    return std::filesystem::exists(lapilli::fs::from_utf8(path), ec);
}

std::string with_slashes(std::string path) {
    std::replace(path.begin(), path.end(), '\\', '/');
    return path;
}

std::string comparable(const std::string& path) { return lapilli::text::ascii_lower(node_path::forward_slashes(path)); }

/** scripts.dev ?? scripts["dev:server"], when there is one. */
bool has_dev_script(const std::string& package_json) {
    const auto file = lapilli::fs::read_file(lapilli::fs::from_utf8(package_json), 16u << 20);
    const auto package = file.status == lapilli::fs::ReadStatus::ok ? lapilli::json::try_parse(file.bytes) : std::nullopt;
    const Json* scripts = package ? fields::member(*package, "scripts") : nullptr;
    if (scripts == nullptr) return false;
    const auto dev = fields::text(*scripts, "dev");
    return dev ? !dev->empty() : !fields::text_or_empty(*scripts, "dev:server").empty();
}

} // namespace

Json discover_services(const Json& catalog, const std::string& ars_root, const std::atomic<bool>* cancel) {
    const Json& services = fields::list(catalog, "services");
    std::set<std::string> covered;
    for (const Json& service : services) {
        if (const auto dir = update::repo_dir_of(service)) covered.insert(comparable(*dir));
    }
    std::vector<std::string> names;
    std::error_code ec;
    for (std::filesystem::directory_iterator it(lapilli::fs::from_utf8(ars_root), ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code status_ec;
        if (it->symlink_status(status_ec).type() != std::filesystem::file_type::directory) continue;
        const std::string name = lapilli::fs::to_utf8(it->path().filename());
        if (!name.empty() && name[0] != '.' && lapilli::text::ascii_lower(name) != "excubitor") names.push_back(name);
    }
    std::sort(names.begin(), names.end(), [](const auto& a, const auto& b) { return js::locale_compare(a, b) < 0; });

    Json candidates = Json::array();
    for (const auto& name : names) {
        if (cancel != nullptr && *cancel) break;
        const std::string path = node_path::join(ars_root, name);
        if (!exists(node_path::join(path, ".git")) || covered.count(comparable(path)) > 0) continue;
        const std::string package_json = node_path::join(path, "package.json");
        const bool has_package = exists(package_json);
        const bool has_compose = exists(node_path::join(path, "docker-compose.yaml")) || exists(node_path::join(path, "docker-compose.yml"));
        const bool has_dev = has_package && has_dev_script(package_json);
        const std::string remote = lapilli::text::js_trim(
            process::safe_exec("git", {"config", "--get", "remote.origin.url"}, path, std::chrono::seconds(1), cancel).value_or(""));
        candidates.push_back(Json{{"name", name}, {"path", with_slashes(path)}, {"hasPackageJson", has_package}, {"hasComposeFile", has_compose},
                                  {"hasDevScript", has_dev}, {"suggestedRuntime", has_compose ? "docker-compose" : has_dev ? "node" : "unknown"},
                                  {"remote", remote.empty() ? Json(nullptr) : Json(remote)}});
    }
    Json missing = Json::array();
    for (const Json& service : services) {
        const auto dir = update::repo_dir_of(service);
        if (dir && !exists(*dir)) missing.push_back(Json{{"code", fields::text_or_empty(service, "code")}, {"repoDir", with_slashes(*dir)}});
    }
    return Json{{"candidates", std::move(candidates)}, {"missing", std::move(missing)}, {"scannedRoot", ars_root}};
}

Discovery::Discovery(DiscoveryDeps deps) : deps_(std::move(deps)) {
    result_ = Json{{"candidates", Json::array()}, {"missing", Json::array()}, {"scannedRoot", deps_.ars_root}};
}

void Discovery::refresh() {
    job_.start([this](const std::atomic<bool>& cancel) {
        try {
            Json next = discover_services(*deps_.catalog->get(), deps_.ars_root, &cancel);
            if (cancel) return;
            deps_.log(30, "discovery scan complete",
                      Json{{"candidates", next["candidates"].size()}, {"missing", next["missing"].size()}, {"root", deps_.ars_root}});
            std::lock_guard lock(mutex_);
            result_ = std::move(next);
            captured_at_ = deps_.now_ms();
        } catch (const std::exception& error) {
            deps_.log(40, "discovery refresh failed", Json{{"err", error.what()}});
        }
    });
}

Json Discovery::current() {
    Json result;
    bool stale = false;
    {
        std::lock_guard lock(mutex_);
        result = result_;
        stale = deps_.now_ms() - captured_at_ >= deps_.cache_ms;
    }
    if (stale) refresh();
    return result;
}

void add_discovery_routes(ApiRouter& router, Discovery& discovery) {
    router.add("GET", "/api/v1/discovery", [&discovery](const ApiRequest&) { return json_response(discovery.current()); });
}

} // namespace excubitor::backend
