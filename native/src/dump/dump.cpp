// Domain: test-environment
// @spec Excubitor の C++ 移行 (native/) / 段と完了条件
#include "dump/dump.hpp"

#include "catalog/loader.hpp"
#include "catalog/roots.hpp"
#include "common/node_path.hpp"
#include "process/inject.hpp"
#include "process/topology.hpp"
#include "secrets/config_paths.hpp"
#include "secrets/config_store.hpp"
#include "secrets/domain_root.hpp"
#include "secrets/key_store.hpp"
#include "secrets/master_key.hpp"
#include "vault/vault.hpp"

#include <lapilli/crypto.hpp>
#include <lapilli/fs.hpp>

#include <algorithm>
#include <filesystem>
#include <optional>
#include <system_error>

namespace excubitor::dump {

namespace {

struct Loaded {
    secrets::MasterKeys keys;
    secrets::ConfigStore config;
    catalog::FragmentContext fragments;
    Json catalog;

    explicit Loaded(DumpContext& context) : keys(*context.env), config(*context.env, keys) {
        fragments.env = context.env;
        fragments.cwd = context.cwd;
        fragments.ars_root = catalog::ars_root(*context.env, context.cwd);
        fragments.domain_root = secrets::domain_root(*context.env, config);
        catalog::LoadedCatalog loaded =
            catalog::load_catalog(fragments, node_path::join(context.cwd, "excubitor.config.yaml"));
        catalog = std::move(loaded.catalog);
        for (std::string& loader_warning : loaded.warnings) context.warnings.push_back(std::move(loader_warning));
        for (const std::string& config_warning : config.warnings()) context.warnings.push_back(config_warning);
    }
};

bool exists(const std::string& path) {
    std::error_code ec;
    return std::filesystem::exists(lapilli::fs::from_utf8(path), ec);
}

/** envDumpBlocker: decrypting must not create keys, and a site must not fetch from its peer. */
std::optional<std::string> env_dump_blocker(const env::Reader& env) {
    const std::string dir = secrets::vault_dir(env);
#ifdef _WIN32
    const char* files[] = {"vault.json", "vault.key.dpapi", "master.key.dpapi"};
#else
    const char* files[] = {"vault.json", "vault.key", "master.key"};
#endif
    for (const char* file : files) {
        const std::string path = node_path::join(dir, file);
        if (!exists(path)) return path + " is missing (a dump must not create keys)";
    }
    vault::Vault shared(dir);
    if (shared.source_peer_id()) return "this site reads its Vault from a source peer (a dump must not fetch or cache)";
    return std::nullopt;
}

} // namespace

Json dump_catalog(DumpContext& context) {
    Loaded loaded(context);
    Json out = Json::object();
    Json files = Json::array();
    for (const std::string& file : catalog::fragment_files(loaded.fragments)) files.push_back(file);
    out["fragment_files"] = std::move(files);
    out["catalog"] = std::move(loaded.catalog);
    return out;
}

Json dump_env(DumpContext& context, const std::vector<std::string>& codes) {
    if (const auto blocker = env_dump_blocker(*context.env)) {
        Json out = Json::object();
        out["skipped"] = *blocker;
        return out;
    }
    Loaded loaded(context);
    vault::SharedVault shared(secrets::vault_dir(*context.env));
    process::InjectContext inject;
    inject.env = context.env;
    inject.cwd = context.cwd;
    inject.ars_root = loaded.fragments.ars_root;
    if (const auto global = loaded.catalog.find("global"); global != loaded.catalog.end() && global->contains("env")) {
        inject.global_env = (*global)["env"];
    }
    inject.topology = process::topology_from_catalog(loaded.catalog, *context.env, context.warnings);
    inject.config = &loaded.config;
    inject.master_keys = &loaded.keys;
    inject.vault = &shared;
    inject.warnings = &context.warnings;

    Json services = Json::object();
    for (const Json& service : loaded.catalog["services"]) {
        const std::string code = service["code"].get<std::string>();
        if (!codes.empty() && std::find(codes.begin(), codes.end(), code) == codes.end()) continue;
        Json entry = Json::object();
        try {
            const Json env = process::resolve_inject_env(service, inject);
            Json names = Json::array();
            Json hashes = Json::object();
            for (const auto& [name, value] : env.items()) {
                names.push_back(name);
                hashes[name] = lapilli::crypto::sha256_hex(value.get<std::string>());
            }
            entry["ok"] = true;
            entry["names"] = std::move(names);
            entry["sha256"] = std::move(hashes);
        } catch (const std::exception& error) {
            entry["ok"] = false;
            entry["error"] = error.what();
        }
        services[code] = std::move(entry);
    }
    Json out = Json::object();
    out["services"] = std::move(services);
    return out;
}

} // namespace excubitor::dump
