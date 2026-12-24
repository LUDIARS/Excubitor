// Domain: scanner
// The slow round (src/scanner/inventory-loop.ts): container states (sync.ts), the git state of every
// checkout (source-git.ts, git-inventory.ts) and the version on disk (version-reconcile.ts). Each
// checkout is read once per round.
#pragma once

#include "common/env.hpp"
#include "db/shared_database.hpp"
#include "monitor/docker_engine.hpp"

#include <lapilli/json.hpp>

#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace excubitor::monitor {

struct GitInfo {
    std::optional<std::string> branch;
    std::optional<std::string> hash;
    std::optional<bool> dirty;
    std::optional<std::string> package_version;
};

/** createGitInventory: readGitInfo with one HEAD read and one `git status` per checkout. */
class GitInventory {
public:
    GitInfo read(const std::string& cwd);

private:
    struct Checkout {
        std::optional<std::string> branch;
        std::optional<std::string> hash;
        std::optional<bool> dirty;
    };
    std::map<std::string, std::string> root_by_cwd_;
    std::map<std::string, Checkout> by_root_;
};

/** readPackageVersion: package.json's version when it is text. */
std::optional<std::string> read_package_version(const std::string& cwd);

struct ContainerState {
    std::optional<std::string> docker_id;
    std::string state;
    lapilli::Json detail;
};
/** inferState: running when all run, stopped when none does, else degraded. */
ContainerState infer_container_state(const lapilli::Json& service, const std::vector<DockerContainer>& containers);

/** getOrCreateLocalHost and heartbeatLocalHost. */
std::string touch_local_host(db::SharedDatabase& database, const std::string& hostname, const std::function<std::string()>& new_id);

struct InventoryDeps {
    std::string root;
    std::string hostname;
    std::function<EngineEndpoint()> docker;
    std::function<std::string()> new_id;
    /** The version of Excubitor itself on disk (resolveBuildVersion), "0.0.0+unversioned" when unknown. */
    std::function<std::string(const lapilli::Json& catalog)> excubitor_disk_version;
    std::function<void(int level, const std::string& message, const lapilli::Json& fields)> log;
};

/** syncDockerInstances. Throws DockerEngineError when the containers cannot be listed. */
void sync_docker_instances(db::SharedDatabase& database, const lapilli::Json& catalog, GitInventory& git, const InventoryDeps& deps);

/** runInventoryPass: a failing step is logged and the next one runs. */
void run_inventory_pass(db::SharedDatabase& database, const lapilli::Json& catalog, const InventoryDeps& deps);

} // namespace excubitor::monitor
