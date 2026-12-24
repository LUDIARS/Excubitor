// Domain: scanner
// @spec 18. v0.9 — 監視ループの軽量化と拠点メッシュ
#include "monitor/inventory.hpp"

#include "common/json_fields.hpp"
#include "common/node_path.hpp"
#include "process/git_head.hpp"
#include "process/service_version.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/process.hpp>
#include <lapilli/text.hpp>

#include <algorithm>

namespace excubitor::monitor {
namespace {

using lapilli::Json;

/** `git status --porcelain`: anything printed means changes; nullopt when git failed. */
std::optional<bool> read_dirty(const std::string& cwd) {
    lapilli::process::Spec spec;
    spec.argv = {"git", "status", "--porcelain"};
    spec.cwd = lapilli::fs::from_utf8(cwd);
    // No index.lock for a read: a status killed at its deadline would leave the lock behind.
    spec.env = {{"GIT_OPTIONAL_LOCKS", "0"}};
    spec.timeout = std::chrono::milliseconds(5000);
    spec.max_stderr = 64u << 10;
    spec.stderr_tail_only = true;
    const auto result = lapilli::process::run(spec);
    if (!result.ok()) return std::nullopt;
    return !result.out.empty();
}

db::Value text_or_null(const std::optional<std::string>& value) { return value ? db::Value(*value) : db::Value(std::monostate{}); }
db::Value flag_or_null(const std::optional<bool>& value) { return value ? db::Value(std::int64_t{*value ? 1 : 0}) : db::Value(std::monostate{}); }

bool is_docker(const Json& service) {
    const std::string runtime = fields::text_or_empty(service, "runtime");
    return runtime == "docker" || runtime == "docker-compose";
}

/** sourceDirectory */
std::optional<std::string> source_directory(const Json& service) {
    if (fields::is_true(service, "monitor_only")) return std::nullopt;
    if (const std::string cwd = fields::text_or_empty(service, "cwd"); !cwd.empty()) return cwd;
    for (const char* key : {"compose_file", "exec", "start_script"}) {
        if (const std::string path = fields::text_or_empty(service, key); !path.empty()) return node_path::dirname(path);
    }
    return std::nullopt;
}

void write_instance(db::Database& db, const std::string& code, const std::string& host_id, const ContainerState& state, const GitInfo& git,
                    const Json& service, const std::function<std::string()>& new_id) {
    const auto rows = db.all("SELECT id FROM services WHERE code = ?1 AND is_active = 1", {code});
    if (rows.empty()) return;
    const std::string service_id = db::as_text(rows[0][0]).value_or("");
    const auto existing = db.all("SELECT id FROM service_instances WHERE service_id = ?1 AND host_id = ?2 LIMIT 1", {service_id, host_id});
    const auto port = fields::number(service, "port");
    const std::vector<db::Value> values{text_or_null(state.docker_id), state.state, text_or_null(git.branch), text_or_null(git.hash),
                                        flag_or_null(git.dirty), text_or_null(git.package_version),
                                        port ? db::Value(static_cast<std::int64_t>(*port)) : db::Value(std::monostate{})};
    std::string id;
    if (!existing.empty()) {
        id = db::as_text(existing[0][0]).value_or("");
        std::vector<db::Value> params = values;
        params.push_back(id);
        db.run(R"SQL(
            UPDATE service_instances
            SET docker_id = ?1, state = ?2, last_seen_at = unixepoch() * 1000, git_branch = ?3, git_hash = ?4, git_dirty = ?5,
                package_version = ?6, port = ?7, updated_at = unixepoch() * 1000
            WHERE id = ?8
        )SQL", params);
    } else {
        id = new_id();
        std::vector<db::Value> params = values;
        params.insert(params.end(), {id, service_id, host_id});
        db.run(R"SQL(
            INSERT INTO service_instances (id, service_id, host_id, docker_id, state, last_seen_at, git_branch, git_hash, git_dirty,
                                           package_version, port, created_at, updated_at)
            VALUES (?8, ?9, ?10, ?1, ?2, unixepoch() * 1000, ?3, ?4, ?5, ?6, ?7, unixepoch() * 1000, unixepoch() * 1000)
        )SQL", params);
    }
    db.run("INSERT INTO liveness_history (service_instance_id, ok, detail) VALUES (?1, ?2, ?3)",
           {id, std::int64_t{state.state == "running" ? 1 : 0}, lapilli::json::stringify(state.detail)});
}

/** syncSourceGitInfo */
void sync_source_git(db::SharedDatabase& database, const Json& catalog, GitInventory& git) {
    for (const Json& service : fields::list(catalog, "services")) {
        if (is_docker(service)) continue;  // the container round writes theirs
        const auto cwd = source_directory(service);
        if (!cwd) continue;
        const GitInfo info = git.read(*cwd);
        // Nothing readable: keep what is known.
        if (!info.hash && !info.branch && !info.package_version) continue;
        database.with([&](db::Database& db) {
            db.run(R"SQL(
                UPDATE service_instances
                SET git_branch = ?2, git_hash = ?3, git_dirty = ?4, package_version = ?5, updated_at = unixepoch() * 1000
                WHERE service_id IN (SELECT id FROM services WHERE code = ?1)
            )SQL", {fields::text_or_empty(service, "code"), text_or_null(info.branch), text_or_null(info.hash), flag_or_null(info.dirty),
                    text_or_null(info.package_version)});
        });
    }
}

/** syncDiskVersions */
void sync_disk_versions(db::SharedDatabase& database, const Json& catalog, const InventoryDeps& deps) {
    for (const Json& service : fields::list(catalog, "services")) {
        if (fields::is_true(service, "monitor_only")) continue;
        const std::string code = fields::text_or_empty(service, "code");
        std::string version;
        try {
            version = code == "excubitor" ? deps.excubitor_disk_version(catalog) : process::service_runtime_version(service);
        } catch (const std::exception& error) {
            deps.log(40, "disk version resolve failed", Json{{"code", code}, {"err", error.what()}});
            continue;
        }
        database.with([&](db::Database& db) {
            db.run(R"SQL(
                UPDATE service_instances SET disk_version = ?2, updated_at = unixepoch() * 1000
                WHERE service_id IN (SELECT id FROM services WHERE code = ?1)
            )SQL", {code, version});
        });
    }
}

} // namespace

std::optional<std::string> read_package_version(const std::string& cwd) {
    const auto read = lapilli::fs::read_file(lapilli::fs::from_utf8(node_path::resolve(cwd, "package.json")), 16u << 20);
    if (read.status != lapilli::fs::ReadStatus::ok) return std::nullopt;
    const auto parsed = lapilli::json::try_parse(lapilli::text::sanitize_utf8(read.bytes));
    return parsed ? fields::text(*parsed, "version") : std::nullopt;
}

GitInfo GitInventory::read(const std::string& cwd) {
    const auto known = root_by_cwd_.find(cwd);
    std::string root;
    if (known != root_by_cwd_.end()) root = known->second;
    else {
        const auto checkout = process::locate_git_checkout(cwd);
        root = checkout ? checkout->worktree_root : cwd;
        root_by_cwd_[cwd] = root;
        if (by_root_.count(root) == 0) {
            const auto head = process::read_head(checkout, cwd);
            by_root_[root] = {head.branch, head.hash, read_dirty(root)};
        }
    }
    const Checkout& checkout = by_root_[root];
    return {checkout.branch, checkout.hash, checkout.dirty, read_package_version(cwd)};
}

ContainerState infer_container_state(const Json& service, const std::vector<DockerContainer>& containers) {
    std::vector<const DockerContainer*> found;
    for (const Json& name : fields::list(service, "container_names")) {
        if (!name.is_string()) continue;
        const std::string wanted = name.get<std::string>();
        // The last container with the name wins, as in Node's Map.
        const auto match = std::find_if(containers.rbegin(), containers.rend(), [&](const DockerContainer& container) {
            return std::find(container.names.begin(), container.names.end(), wanted) != container.names.end();
        });
        if (match != containers.rend()) found.push_back(&*match);
    }
    if (found.empty()) return {std::nullopt, "stopped", Json{{"reason", "no container matched"}}};
    const auto all = [&found](auto&& test) { return std::all_of(found.begin(), found.end(), test); };
    ContainerState state;
    state.docker_id = found.front()->id;
    if (all([](const DockerContainer* c) { return c->state == "running"; })) state.state = "running";
    else if (all([](const DockerContainer* c) { return c->state == "exited" || c->state == "dead" || c->state == "created"; })) state.state = "stopped";
    else state.state = "degraded";
    Json rows = Json::array();
    for (const DockerContainer* container : found) {
        Json row = Json::object();
        row["id"] = container->id;
        row["names"] = container->names;
        row["state"] = container->state;
        row["status"] = container->status;
        rows.push_back(std::move(row));
    }
    state.detail = Json::object();
    state.detail["containers"] = std::move(rows);
    return state;
}

std::string touch_local_host(db::SharedDatabase& database, const std::string& hostname, const std::function<std::string()>& new_id) {
    return database.with([&](db::Database& db) {
        const auto rows = db.all("SELECT id FROM hosts WHERE hostname = ?1", {hostname});
        if (!rows.empty()) {
            db.run("UPDATE hosts SET last_heartbeat_at = unixepoch() * 1000, updated_at = unixepoch() * 1000 WHERE hostname = ?1", {hostname});
            return db::as_text(rows[0][0]).value_or("");
        }
        const std::string id = new_id();
        db.run("INSERT INTO hosts (id, name, hostname, agent_version, last_heartbeat_at) VALUES (?1, ?2, ?2, '0.1.0-local', unixepoch() * 1000)",
               {id, hostname});
        return id;
    });
}

void sync_docker_instances(db::SharedDatabase& database, const Json& catalog, GitInventory& git, const InventoryDeps& deps) {
    const auto containers = list_containers(deps.docker());
    const std::string host_id = touch_local_host(database, deps.hostname, deps.new_id);
    for (const Json& service : fields::list(catalog, "services")) {
        if (!is_docker(service) || fields::list(service, "container_names").empty()) continue;
        const ContainerState state = infer_container_state(service, containers);
        std::optional<std::string> cwd;
        if (!fields::is_true(service, "monitor_only")) {
            cwd = fields::text(service, "cwd");
            if (!cwd) {
                if (const std::string compose = fields::text_or_empty(service, "compose_file"); !compose.empty()) cwd = node_path::dirname(compose);
            }
        }
        const GitInfo info = cwd && !cwd->empty() ? git.read(*cwd) : GitInfo{};
        database.transaction([&](db::Database& db) {
            write_instance(db, fields::text_or_empty(service, "code"), host_id, state, info, service, deps.new_id);
        });
    }
}

void run_inventory_pass(db::SharedDatabase& database, const Json& catalog, const InventoryDeps& deps) {
    GitInventory git;
    const auto step = [&deps](const char* failure, const std::function<void()>& work) {
        try {
            work();
        } catch (const std::exception& error) {
            deps.log(40, failure, Json{{"err", error.what()}});
        }
    };
    step("docker scan failed", [&] { sync_docker_instances(database, catalog, git, deps); });
    step("source git sync failed", [&] { sync_source_git(database, catalog, git); });
    step("disk version sync failed", [&] { sync_disk_versions(database, catalog, deps); });
}

} // namespace excubitor::monitor
