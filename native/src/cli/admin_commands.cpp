// Domain: operator-cli
// @spec Excubitor の C++ 移行 (native/) / 段6g で変えたもの
#include "cli/admin_commands.hpp"

#include "catalog/root_catalog.hpp"
#include "cli/console.hpp"
#include "common/env.hpp"
#include "common/json_fields.hpp"
#include "common/private_file.hpp"
#include "federation/mesh_policy.hpp"
#include "process/process_log.hpp"
#include "release/build.hpp"
#include "release/manifest.hpp"
#include "secrets/agent_token.hpp"
#include "secrets/master_key.hpp"
#include "secrets/service_agent_token.hpp"

#include <lapilli/crypto.hpp>
#include <lapilli/fs.hpp>
#include <lapilli/text.hpp>

#include <filesystem>
#include <stdexcept>

namespace excubitor::cli {
namespace {

using lapilli::Json;

const env::Reader& env_now() { return env::process_reader(); }

/** A warning of the shared parts, on stderr: stdout holds the token alone. */
void warn(int level, const std::string& message, const Json&) {
    if (level >= 40) write_to(stderr, message + "\n");
}

/** A token is printed only to the terminal of the user who owns its file or the master key. */
int agent_token(const Args& args) {
    constexpr const char* kUsage = "usage: agent-token mesh | rotate-mesh | service <code>\n";
    const std::string command = args.size() > 1 ? args[1] : "";
    if (command == "mesh") {
        write_to(stderr, "mesh token (" + secrets::mesh_token_path(env_now()) + "):\n");
        const std::string shared = secrets::load_or_create_agent_token(env_now(), warn);
        write_to(stdout, secrets::load_or_create_mesh_token(env_now(), shared, warn) + "\n");
        return 0;
    }
    if (command == "rotate-mesh") {
        if (!env_now().get("EXCUBITOR_MESH_TOKEN").value_or("").empty()) throw std::runtime_error("EXCUBITOR_MESH_TOKEN is set; rotate it in the site env instead");
        const std::string token = lapilli::crypto::random_hex(32);
        replace_private_file(secrets::mesh_token_path(env_now()), token);
        write_to(stderr, "mesh token rotated. Restart Excubitor and update this site's token on every peer.\n");
        write_to(stdout, token + "\n");
        return 0;
    }
    if (command == "service" && args.size() > 2 && secrets::is_service_code(args[2])) {
        write_to(stdout, secrets::service_agent_token(args[2], secrets::MasterKeys(env_now()).current()) + "\n");
        return 0;
    }
    write_to(stderr, kUsage);
    return 2;
}

/** While a site has no Cernere yet, its registered peers may still watch it with the old shared token, and nothing more. */
int mesh_legacy_monitor(const Args& args) {
    const std::string command = args.size() > 1 ? args[1] : "";
    const std::string path = federation::legacy_monitor_path(env_now());
    if (command == "enable") {
        const std::string reason = lapilli::text::js_trim(option(args, "reason").value_or(""));
        if (reason.empty()) {
            write_to(stderr, "enable requires --reason \"<why / until when>\"\n");
            return 2;
        }
        if (lapilli::text::js_length(reason) > 500) throw std::runtime_error("the reason is longer than 500 characters");
        Json migration = Json::object();
        migration["version"] = 1;
        migration["mode"] = "legacy-monitor";
        migration["enabled_at"] = process::iso_now();
        migration["reason"] = reason;
        replace_private_file(path, lapilli::json::stringify(migration, 2) + "\n");
    } else if (command == "disable") {
        std::filesystem::remove(lapilli::fs::from_utf8(path));
    } else if (command != "status") {
        write_to(stderr, "usage: mesh-legacy-monitor status | enable --reason \"<text>\" | disable\n");
        return 2;
    }
    Json told = Json::object();
    told["file"] = path;
    told.update(federation::describe_mesh_auth(env_now()));
    print(told);
    return 0;
}

int release_command(const Args& args) {
    const std::string root = lapilli::fs::to_utf8(std::filesystem::current_path());
    std::string target;
    for (std::size_t i = 1; i < args.size() && target.empty(); ++i) {
        if (!args[i].starts_with("--")) target = args[i];
    }
    const auto known = [&root] {
        std::vector<std::string> names;
        for (const auto& file : release::list_manifests(root)) names.push_back(file.name);
        return names.empty() ? std::string("(none)") : lapilli::text::js_join(names, ", ");
    };
    if (target.empty()) {
        write_to(stderr, "usage: release <name|path.yaml> [--version <v>] [--dry-run] [--skip-build] [--skip-install] [--skip-archive]\nmanifests: " + known() + "\n");
        return 2;
    }
    const bool is_file = target.ends_with(".yaml") || target.ends_with(".yml");
    const auto path = is_file ? std::optional(target) : release::manifest_path(root, target);
    if (!path) {
        write_to(stderr, "manifest not found: " + target + "\navailable: " + known() + "\n");
        return 2;
    }
    const Json manifest = release::load_manifest(*path);
    release::BuildOptions options;
    options.root = root;
    try {
        options.catalog = catalog::load_root_catalog(env_now(), root).catalog;
    } catch (const std::exception&) {
        // Only components without a path need it, and the plan says so for those.
    }
    if (flag(args, "dry-run")) {
        const auto plan = release::plan_release(manifest, options.catalog, root);
        Json told = Json::object();
        told["name"] = manifest["name"];
        told["errors"] = plan.errors;
        told["components"] = Json::array();
        for (const auto& component : plan.components) {
            Json item = Json::object();
            item["code"] = component.code;
            item["role"] = component.role;
            item["repoDir"] = component.repo_dir.empty() ? Json(nullptr) : Json(component.repo_dir);
            item["bundleSubdir"] = component.bundle_subdir;
            item["build"] = component.component["build"];
            told["components"].push_back(std::move(item));
        }
        print(told);
        return plan.errors.empty() ? 0 : 1;
    }
    options.version = option(args, "version");
    options.skip_build = flag(args, "skip-build");
    options.skip_install = flag(args, "skip-install");
    options.skip_archive = flag(args, "skip-archive");
    options.built_at = process::iso_now();
    const Json result = release::build_release(manifest, options);
    print(result);
    return fields::is_true(result, "ok") ? 0 : 1;
}

} // namespace

std::optional<int> run_admin_command(const std::vector<std::string>& args) {
    const std::string name = args.empty() ? "" : args[0];
    int (*const command)(const Args&) = name == "agent-token" ? agent_token : name == "mesh-legacy-monitor" ? mesh_legacy_monitor : name == "release" ? release_command : nullptr;
    if (command == nullptr) return std::nullopt;
    int code = 0;
    const int failed = guarded(name, [&] { code = command(args); });
    return failed != 0 ? failed : code;
}

} // namespace excubitor::cli
