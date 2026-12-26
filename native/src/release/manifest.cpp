// Domain: release
#include "release/manifest.hpp"

#include "catalog/yaml_js.hpp"
#include "catalog/zod.hpp"
#include "common/js_object.hpp"
#include "common/json_fields.hpp"
#include "common/node_path.hpp"
#include "process/exec_capture.hpp"
#include "update/checkout.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/text.hpp>

#include <algorithm>
#include <filesystem>
#include <regex>
#include <stdexcept>

namespace excubitor::release {
namespace {

using lapilli::Json;

bool exists(const std::string& path) {
    std::error_code error;
    return std::filesystem::exists(lapilli::fs::from_utf8(path), error);
}

zod::SchemaPtr manifest_schema() {
    using namespace zod;
    const auto texts = [](Json fallback) { return with_default(array(string()), std::move(fallback)); };
    const auto component = object({
        {"code", string()},
        {"role", enumeration({"primary", "lib", "cli", "optional"})},
        {"path", optional(string())},
        {"build", texts(Json::array())},
        {"include", texts(Json::array({"dist", "package.json", "package-lock.json"}))},
        {"prod_install", with_default(boolean(), true)},
        {"bin_name", optional(string())},
        {"bin_entry", optional(string())},
    });
    const Json start_args = Json::array({std::string("dist/index.js")});
    Json start = Json::object();
    start["cmd"] = "node";
    start["args"] = start_args;
    Json runtime = Json::object();
    runtime["bundle"] = false;
    return object({
        {"name", string()},
        {"display_name", optional(string())},
        {"description", optional(string())},
        {"primary", string()},
        {"components", array(component, 1)},
        {"output_dir", with_default(string(), "dist/releases")},
        {"start_command", with_default(object({{"cmd", with_default(string(), "node")}, {"args", texts(start_args)}}), start)},
        {"runtime", with_default(object({{"bundle", with_default(boolean(), false)}, {"node_path", optional(string())}}), runtime)},
        {"readme_notes", texts(Json::array())},
    });
}

} // namespace

bool is_identifier(const std::string& value) {
    static const std::regex kShape("[0-9A-Za-z][0-9A-Za-z._+-]{0,63}");
    return std::regex_match(value, kShape);
}

std::vector<ManifestFile> list_manifests(const std::string& root) {
    std::vector<ManifestFile> found;
    std::error_code error;
    for (std::filesystem::directory_iterator entry(lapilli::fs::from_utf8(node_path::join(root, "releases")), error), end; !error && entry != end; entry.increment(error)) {
        const std::string file = lapilli::fs::to_utf8(entry->path().filename());
        for (const std::string ending : {".yaml", ".yml"}) {
            if (file.ends_with(ending)) found.push_back({file.substr(0, file.size() - ending.size()), node_path::join(root, "releases/" + file)});
        }
    }
    std::sort(found.begin(), found.end(), [](const auto& a, const auto& b) { return js::locale_compare(a.name, b.name) < 0; });
    return found;
}

std::optional<std::string> manifest_path(const std::string& root, const std::string& name) {
    for (const auto& file : list_manifests(root)) {
        if (file.name == name) return file.path;
    }
    return std::nullopt;
}

Json parse_manifest(const Json& raw) {
    zod::Context context;
    auto manifest = zod::safe_parse(*manifest_schema(), raw, context);
    if (!manifest) throw std::runtime_error(context.first_issue().value_or("invalid manifest"));
    const std::string name = "manifest \"" + (*manifest)["name"].get<std::string>() + "\": ";
    std::vector<std::string> primary;
    for (const auto& component : (*manifest)["components"]) {
        if (component["role"] == "primary") primary.push_back(component["code"].get<std::string>());
    }
    if (primary.size() != 1) throw std::runtime_error(name + "role=primary の component はちょうど 1 つ必要 (現在 " + std::to_string(primary.size()) + ")");
    const std::string wanted = (*manifest)["primary"].get<std::string>();
    if (primary[0] != wanted) throw std::runtime_error(name + "primary \"" + wanted + "\" が role=primary component (" + primary[0] + ") と一致しない");
    for (const auto& component : (*manifest)["components"]) {
        if (component["role"] != "cli") continue;
        if (fields::text_or_empty(component, "bin_name").empty() || fields::text_or_empty(component, "bin_entry").empty()) {
            throw std::runtime_error("component \"" + component["code"].get<std::string>() + "\": role=cli には bin_name と bin_entry が必要");
        }
    }
    return *manifest;
}

Json load_manifest(const std::string& path) {
    return parse_manifest(catalog::load_yaml(lapilli::fs::read_file_or_throw(lapilli::fs::from_utf8(path), 1u << 20)).value_or(Json(nullptr)));
}

std::vector<const PlannedComponent*> Plan::build_order() const {
    std::vector<const PlannedComponent*> order;
    for (const bool last : {false, true}) {
        for (const auto& component : components) {
            if ((component.role == "primary") == last) order.push_back(&component);
        }
    }
    return order;
}

const PlannedComponent* Plan::primary() const {
    for (const auto& component : components) {
        if (component.role == "primary") return &component;
    }
    return nullptr;
}

Plan plan_release(const Json& manifest, const Json& catalog, const std::string& root) {
    Plan plan;
    for (const auto& component : fields::list(manifest, "components")) {
        PlannedComponent planned;
        planned.component = component;
        planned.code = fields::text_or_empty(component, "code");
        planned.role = fields::text_or_empty(component, "role");
        planned.bundle_subdir = planned.role == "primary" ? "app" : "packages/" + planned.code;
        std::string dir = fields::text_or_empty(component, "path");
        if (dir.empty()) {
            for (const auto& service : fields::list(catalog, "services")) {
                if (fields::text(service, "code") != planned.code) continue;
                dir = update::repo_dir_of(service).value_or("");
                break;
            }
        }
        if (dir.empty()) plan.errors.push_back("component \"" + planned.code + "\": repo パス未解決 (path 未指定かつ catalog に無い)");
        else planned.repo_dir = node_path::resolve(root, dir);
        if (!planned.repo_dir.empty() && !exists(planned.repo_dir)) plan.errors.push_back("component \"" + planned.code + "\": repo dir が存在しない: " + planned.repo_dir);
        plan.components.push_back(std::move(planned));
    }
    return plan;
}

Json git_meta(const std::string& repo_dir) {
    Json meta = Json::object();
    meta["branch"] = nullptr;
    meta["commit"] = nullptr;
    meta["dirty"] = false;
    if (repo_dir.empty() || !exists(node_path::join(repo_dir, ".git"))) return meta;
    const auto git = [&repo_dir](const std::vector<std::string>& args) { return process::safe_exec("git", args, repo_dir); };
    const auto line = [&git](const std::vector<std::string>& args) {
        const std::string text = lapilli::text::js_trim(git(args).value_or(""));
        return text.empty() ? Json(nullptr) : Json(text);
    };
    meta["branch"] = line({"rev-parse", "--abbrev-ref", "HEAD"});
    meta["commit"] = line({"rev-parse", "--short", "HEAD"});
    meta["dirty"] = !git({"status", "--porcelain"}).value_or("").empty();
    return meta;
}

} // namespace excubitor::release
