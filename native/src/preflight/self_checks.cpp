// Domain: startup-preflight
#include "preflight/self_checks.hpp"

#include "common/json_fields.hpp"
#include "common/node_path.hpp"
#include "common/service_port.hpp"
#include "preflight/platform.hpp"
#include "preflight/service_checks.hpp"
#include "process/port_rules.hpp"
#include "process/topology.hpp"
#include "secrets/config_paths.hpp"
#include "secrets/key_store.hpp"
#include "supervisor/excubitor_backend.hpp"
#include "supervisor/state_store.hpp"
#include "vault/vault_doc.hpp"

#include <lapilli/fs.hpp>

#include <algorithm>
#include <array>
#include <concepts>
#include <filesystem>
#include <fstream>
#include <string_view>
#include <system_error>
#include <vector>

namespace excubitor::preflight {
namespace {

namespace stdfs = std::filesystem;

constexpr std::size_t kMaxStateBytes = 16u << 20;

bool exists(const std::string& path) {
    std::error_code ec;
    return stdfs::exists(lapilli::fs::from_utf8(path), ec);
}

bool is_file(const std::string& path) {
    std::error_code ec;
    return stdfs::is_regular_file(lapilli::fs::from_utf8(path), ec);
}

std::string in_data(const std::string& root_dir, const char* name) {
    return node_path::join(node_path::join(root_dir, "data"), name);
}

void check_catalog(const SelfSources& sources, Checks& out) {
    if (!sources.catalog.loaded) {
        out.push_back({"self.catalog", Status::fail, "", "catalog を読めない: " + sources.catalog.error});
        return;
    }
    std::vector<std::string> warnings = sources.catalog.loaded->warnings;
    try {
        (void)process::topology_from_catalog(sources.catalog.loaded->catalog, sources.env, warnings);
        out.push_back({"self.catalog", Status::ok, "", "読めて、port の参照も解決できる"});
    } catch (const std::invalid_argument& error) {
        out.push_back({"self.catalog", Status::fail, "", std::string("port の参照を解決できない: ") + error.what()});
    }
    for (const std::string& warning : warnings) out.push_back({"self.catalog", Status::warn, "", warning});
}

void check_artifact(const SelfSources& sources, Checks& out) {
    std::vector<std::string> missing;
    for (const std::string_view name : {"excubitor-supervisor", "excubitor-backend"}) {
        const std::string path = node_path::join(sources.program_dir, name);
        if (const auto found = find_program(path, {}, {})) out.push_back({"self.artifact", Status::ok, *found, "ある"});
        else missing.push_back(path);
    }
    if (missing.empty()) return;
    // The Node build is whole on its own: its supervisor starts its own backend.
    const std::string dist = node_path::join(sources.root_dir, "dist");
    if (missing.size() == 2 && is_file(node_path::join(dist, "server.js")) &&
        is_file(node_path::join(dist, "service-runner.js"))) {
        out.push_back({"self.artifact", Status::ok, dist, "Node 版のビルドがある"});
        return;
    }
    for (const std::string& path : missing) out.push_back({"self.artifact", Status::fail, path, "実行ファイルが無い"});
}

/** self.port: the port, when it is set and right. */
std::optional<int> check_port(const env::Reader& env, Checks& out) {
    const auto configured = env.get("EXCUBITOR_PORT");
    if (!configured) {
        out.push_back({"self.port", Status::warn, "EXCUBITOR_PORT", "未設定。監督役の --port で渡す構成だけで動く"});
        return std::nullopt;
    }
    try {
        const int port = required_service_port(configured);
        out.push_back({"self.port", Status::ok, "EXCUBITOR_PORT", "正しい"});
        return port;
    } catch (const std::invalid_argument&) {
        out.push_back({"self.port", Status::fail, "EXCUBITOR_PORT", "1〜65535 の整数ではない"});
        return std::nullopt;
    }
}

void check_data(const std::string& root_dir, Checks& out) {
    const std::string path = node_path::join(root_dir, "data");
    std::error_code ec;
    if (!exists(path)) {
        const bool can_create = platform::is_writable_folder(root_dir);
        out.push_back({"self.data", can_create ? Status::warn : Status::fail, path,
                       can_create ? "まだ無い。起動時に作る" : "まだ無く、親のフォルダに書き込めない"});
    } else if (!stdfs::is_directory(lapilli::fs::from_utf8(path), ec)) {
        out.push_back({"self.data", Status::fail, path, "フォルダではない"});
    } else {
        const bool writable = platform::is_writable_folder(path);
        out.push_back({"self.data", writable ? Status::ok : Status::fail, path, writable ? "書き込める" : "書き込めない"});
    }
}

/** self.state: the recorded backend's pid when the supervisor's record has one. */
std::optional<long long> check_state(const std::string& root_dir, Checks& out) {
    const std::string path = in_data(root_dir, "local-control-state.json");
    const auto read = lapilli::fs::read_file(lapilli::fs::from_utf8(path), kMaxStateBytes);
    if (read.status == lapilli::fs::ReadStatus::missing) {
        out.push_back({"self.state", Status::ok, path, "まだ無い"});
        return std::nullopt;
    }
    try {
        if (read.status != lapilli::fs::ReadStatus::ok) throw supervisor::StateFileError("unreadable");
        const Json state = supervisor::parse_persisted_state(read.bytes);
        out.push_back({"self.state", Status::ok, path, "正しい"});
        const Json* backend = fields::member(state, "excubitor");
        const auto pid = backend == nullptr ? std::nullopt : fields::number(*backend, "pid");
        return pid ? std::optional<long long>(static_cast<long long>(*pid)) : std::nullopt;
    } catch (const supervisor::StateFileError&) {
        out.push_back({"self.state", Status::fail, path, "監督役の状態ファイルが壊れているか、読めない"});
        return std::nullopt;
    }
}

void check_database(const std::string& root_dir, Checks& out) {
    const std::string path = in_data(root_dir, "excubitor.sqlite");
    if (!exists(path)) {
        out.push_back({"self.database", Status::ok, path, "まだ無い。起動時に作る"});
        return;
    }
    constexpr std::string_view kMagic("SQLite format 3\0", 16);
    std::array<char, 16> head{};
    std::ifstream file(lapilli::fs::from_utf8(path), std::ios::binary);
    file.read(head.data(), static_cast<std::streamsize>(head.size()));
    const auto count = static_cast<std::size_t>(file.gcount());
    // SQLite takes an empty file for a new database.
    const bool valid = file.is_open() && (count == 0 ? file.eof() : std::string_view(head.data(), count) == kMagic);
    out.push_back({"self.database", valid ? Status::ok : Status::fail, path,
                   valid ? "SQLite のファイル" : "SQLite のファイルではないか、読めない"});
}

struct KeyState {
    bool usable = false;
};

/** One key: readable, missing while nothing is encrypted with it yet, or missing with data behind it. */
template <typename Load>
    requires std::invocable<Load>
KeyState check_key(const char* id, const secrets::KeyLocation& location, bool needed, Load load, Checks& out) {
    if (const auto problem = platform::key_file_problem(location.path)) {
        out.push_back({id, Status::fail, "", *problem});
        return {};
    }
    try {
        load();
        out.push_back({id, Status::ok, "", "読める"});
        return {true};
    } catch (const std::exception&) {
        if (exists(location.path)) {
            out.push_back({id, Status::fail, "", "鍵のファイルはあるが、使えない"});
        } else if (needed) {
            out.push_back({id, Status::fail, "", "暗号化したデータがあるのに、鍵が無い"});
        } else if (platform::creates_missing_keys()) {
            out.push_back({id, Status::ok, "", "まだ無い。初回の起動で作る"});
        } else {
            out.push_back({id, Status::warn, "", "まだ無い"});
        }
        return {};
    }
}

void check_config(const SelfSources& sources, Checks& out) {
    const bool stored = exists(secrets::config_path(sources.env));
    const auto location = secrets::key_location(secrets::master_key_dir(sources.env), "master.key");
    const auto key = check_key("self.master_key", location, stored, [&sources] { (void)sources.keys.current(); }, out);
    if (!stored) {
        out.push_back({"self.config", Status::ok, "", "暗号化設定はまだ無い"});
        return;
    }
    if (!key.usable) {
        out.push_back({"self.config", Status::unknown, "", "鍵を使えないので確かめられない"});
        return;
    }
    // Every failure reads as an empty configuration and leaves a warning.
    (void)sources.config.value();
    const bool opened = sources.config.warnings().empty();
    out.push_back({"self.config", opened ? Status::ok : Status::fail, "",
                   opened ? "今の鍵で復号できる" : "暗号化設定が壊れているか、今の鍵で復号できない"});
}

void check_vault(const SelfSources& sources, Checks& out) {
    const std::string dir = secrets::vault_dir(sources.env);
    bool sealed = false;
    try {
        const auto doc = vault::read_vault(node_path::join(dir, "vault.json"));
        sealed = !doc.entries.empty() || !doc.cache.empty();
    } catch (const std::exception&) {
        out.push_back({"self.vault", Status::fail, "", "Vault の文書が正しくない"});
        return;
    }
    const auto location = secrets::key_location(dir, "vault.key");
    const auto key = check_key("self.vault_key", location, sealed, [&location] {
        if (!secrets::load_stored_key(location)) throw secrets::KeyStoreError("missing");
    }, out);
    try {
        sources.vault.verify_encryption();
        out.push_back({"self.vault", Status::ok, "", "全部の値と控えを復号できる"});
    } catch (const std::exception&) {
        if (key.usable) {
            out.push_back({"self.vault", Status::fail, "", "文書が正しくないか、今の鍵で復号できない値がある"});
        } else {
            out.push_back({"self.vault", Status::unknown, "", "鍵を使えないので確かめられない"});
        }
    }
}

void check_settings(const SelfSources& sources, Checks& out) {
    const Json* settings = fields::member(sources.config.value(), "settings");
    const Json* configured = settings == nullptr ? nullptr : fields::member(*settings, "backendReadinessTimeoutMs");
    const auto resolved = supervisor::resolve_backend_readiness_timeout(
        sources.env.get(supervisor::kBackendReadinessTimeoutEnv), configured == nullptr ? Json(nullptr) : *configured);
    if (resolved.ignored.empty()) out.push_back({"self.settings", Status::ok, "", "範囲内"});
    for (const std::string& ignored : resolved.ignored) {
        // Its detail repeats the raw value; the name before the colon is enough.
        const bool from_env = ignored.starts_with("env");
        out.push_back({"self.settings", Status::warn, from_env ? supervisor::kBackendReadinessTimeoutEnv : "backendReadinessTimeoutMs",
                       "本体の起動待ちの時間が範囲外。使わずに次の値で動く"});
    }
}

void check_own_ports(const SelfSources& sources, std::optional<int> port, std::optional<long long> recorded, Checks& out) {
    Json self = Json::object();
    if (sources.catalog.loaded) {
        for (const Json& service : fields::list(sources.catalog.loaded->catalog, "services")) {
            if (fields::text_or_empty(service, "code") == "excubitor") self = service;
        }
    }
    if (port) self["port"] = *port;
    for (const auto& declared : process::managed_ports_for_service(self)) {
        const std::string subject = declared.role + ":" + std::to_string(declared.port);
        if (!sources.ports.listeners) {
            out.push_back({"port.in_use", Status::unknown, subject, "待ち受けの一覧を読めない"});
            continue;
        }
        const auto holder = std::ranges::find_if(*sources.ports.listeners,
                                                 [&declared](const auto& listener) { return listener.port == declared.port; });
        if (holder == sources.ports.listeners->end()) {
            out.push_back({"port.in_use", Status::ok, subject, "空き"});
        } else if (recorded && std::ranges::find(holder->pids, *recorded) != holder->pids.end()) {
            out.push_back({"port.in_use", Status::ok, subject, "記録にある本体が使っている"});
        } else {
            out.push_back({"port.in_use", Status::warn, subject, "使用中。記録にある本体のものとは確かめられない"});
        }
    }
}

} // namespace

void check_self(const SelfSources& sources, Checks& out) {
    check_catalog(sources, out);
    check_artifact(sources, out);
    const auto port = check_port(sources.env, out);
    check_data(sources.root_dir, out);
    const auto recorded = check_state(sources.root_dir, out);
    check_database(sources.root_dir, out);
    check_config(sources, out);
    check_vault(sources, out);
    check_settings(sources, out);
    check_own_ports(sources, port, recorded, out);
}

} // namespace excubitor::preflight
