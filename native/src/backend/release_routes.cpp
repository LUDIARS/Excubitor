// Domain: http-api
#include "backend/release_routes.hpp"

#include "common/body_reader.hpp"
#include "common/json_fields.hpp"
#include "process/process_log.hpp"
#include "release/build.hpp"
#include "release/manifest.hpp"

#include <atomic>
#include <memory>

namespace excubitor::backend {
namespace {

using lapilli::Json;

Json summary(const release::ManifestFile& file) {
    Json item = Json::object();
    try {
        const Json manifest = release::load_manifest(file.path);
        // The other routes find it by the file's name.
        if (manifest["name"] != file.name) throw std::runtime_error("name \"" + manifest["name"].get<std::string>() + "\" is not the file's name");
        item["name"] = manifest["name"];
        item["display_name"] = fields::text(manifest, "display_name").value_or(manifest["name"].get<std::string>());
        item["description"] = fields::or_null(fields::text(manifest, "description"));
        item["primary"] = manifest["primary"];
        item["components"] = Json::array();
        for (const auto& component : manifest["components"]) {
            Json one = Json::object();
            one["code"] = component["code"];
            one["role"] = component["role"];
            item["components"].push_back(std::move(one));
        }
        item["error"] = nullptr;
    } catch (const std::exception& error) {
        item = Json::object();
        item["name"] = file.name;
        item["error"] = error.what();
    }
    return item;
}

/** Answers for a manifest that is there and good. */
LocalResponse with_manifest(const std::string& root, const std::string& name, const std::function<LocalResponse(const Json& manifest)>& answer) {
    const auto path = release::manifest_path(root, name);
    if (!path) return json_response(Json{{"error", "not_found"}}, 404);
    Json manifest;
    try {
        manifest = release::load_manifest(*path);
    } catch (const std::exception& error) {
        return json_response(Json{{"error", "invalid_manifest"}, {"message", error.what()}}, 400);
    }
    return answer(manifest);
}

LocalResponse detail(const Json& manifest, const ReleaseRoutesDeps& deps) {
    const auto plan = release::plan_release(manifest, deps.catalog(), deps.root);
    Json answer = Json::object();
    answer["manifest"] = manifest;
    answer["plan"] = Json::object();
    answer["plan"]["errors"] = plan.errors;
    answer["plan"]["components"] = Json::array();
    for (const auto& component : plan.components) {
        Json item = Json::object();
        item["code"] = component.code;
        item["role"] = component.role;
        item["repoDir"] = component.repo_dir.empty() ? Json(nullptr) : Json(component.repo_dir);
        item["bundleSubdir"] = component.bundle_subdir;
        item["git"] = release::git_meta(component.repo_dir);
        answer["plan"]["components"].push_back(std::move(item));
    }
    return json_response(answer);
}

LocalResponse build(const Json& manifest, const ApiRequest& request, const ReleaseRoutesDeps& deps, std::atomic_flag& building) {
    fields::BodyReader body(request.json_or_empty());
    release::BuildOptions options;
    options.version = body.optional_text("version");
    if (options.version && !release::is_identifier(*options.version)) body.field_error("version", "invalid release version");
    options.skip_build = body.optional_boolean("skipBuild").value_or(false);
    options.skip_install = body.optional_boolean("skipInstall").value_or(false);
    options.skip_archive = body.optional_boolean("skipArchive").value_or(false);
    if (!body.ok()) return json_response(Json{{"error", "invalid_body"}, {"detail", body.flatten()}}, 400);
    // Two builds would clear each other's bundle directory and build in the same checkouts.
    if (building.test_and_set()) return json_response(Json{{"error", "build_in_progress"}}, 409);
    const std::unique_ptr<std::atomic_flag, void (*)(std::atomic_flag*)> done(&building, [](std::atomic_flag* flag) { flag->clear(); });
    options.root = deps.root;
    options.catalog = deps.catalog();
    options.built_at = process::iso_now();
    try {
        Json result = release::build_release(manifest, options);
        const bool ok = fields::is_true(result, "ok");
        if (result["stage"] == "done") {
            deps.log(30, "release build finished", Json{{"name", result["name"]}, {"version", result["version"]}, {"bundleDir", result["bundleDir"]}, {"zipPath", result["zipPath"]}, {"ok", ok}});
        }
        if (ok) return json_response(result);
        // "plan": what was asked for cannot be built; no step has run.
        const bool unfit = result["stage"] == "plan";
        result["error"] = unfit ? "invalid_plan" : "build_failed";
        return json_response(result, unfit ? 400 : 500);
    } catch (const std::exception& error) {
        return json_response(Json{{"error", "build_failed"}, {"message", error.what()}}, 500);
    }
}

} // namespace

void add_release_routes(ApiRouter& router, const ReleaseRoutesDeps& deps) {
    router.add("GET", "/api/v1/releases", [deps](const ApiRequest&) {
        Json answer = Json::object();
        answer["releases"] = Json::array();
        for (const auto& file : release::list_manifests(deps.root)) answer["releases"].push_back(summary(file));
        return json_response(answer);
    });
    router.add("GET", "/api/v1/releases/:name", [deps](const ApiRequest& request) {
        return with_manifest(deps.root, request.param("name"), [&deps](const Json& manifest) { return detail(manifest, deps); });
    });
    const auto building = std::make_shared<std::atomic_flag>();
    router.add("POST", "/api/v1/releases/:name/build", [deps, building](const ApiRequest& request) {
        return with_manifest(deps.root, request.param("name"), [&](const Json& manifest) { return build(manifest, request, deps, *building); });
    });
}

} // namespace excubitor::backend
