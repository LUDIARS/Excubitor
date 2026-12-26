// Domain: local-postgres
// Sets up the control DB from inside the backend, so that only the Vault's owner writes it (src/local-postgres/setup.ts,
// SPEC-EX-LOCAL-POSTGRES). A password is made and kept in the Vault before it is used.
#pragma once

#include "common/env.hpp"
#include "local_postgres/roles.hpp"
#include "local_postgres/runners.hpp"
#include "vault/vault.hpp"

#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace excubitor::local_postgres {

/** The catalog code; its `port` is the only source of the port. */
inline constexpr const char* kCode = "pg-local";

struct Paths {
    /** %ProgramData%\LUDIARS\pg-local, or EXCUBITOR_PG_LOCAL_ROOT */
    std::string root;
    /** <root>\bin\<version> */
    std::string install_dir;
    std::string bin_dir;
    std::string data_dir;
};
Paths paths(const env::Reader& env);

struct SetupDeps {
    vault::SharedVault* vault = nullptr;
    /** The catalog's port; nullopt without the entry. */
    std::function<std::optional<int>()> port;
    std::function<long long()> now_ms;
    const env::Reader* env = &env::process_reader();
    /** Tests. */
    std::optional<std::string> secret_dir = std::nullopt;
    std::function<void(const RunnerContext& context, const std::string& data_dir, const std::string& password)> initdb = run_initdb;
    std::function<void(const RunnerContext& context, const PsqlScript& psql)> psql = run_psql_script;
};

class Setup {
public:
    explicit Setup(SetupDeps deps);

    /** {installed, cluster, port, entries: [{name, set}]}: names only, never a value. */
    lapilli::Json status();
    /** Makes the cluster once and writes its settings every time: {status: "initialized" | "configured"}. */
    lapilli::Json initialize();
    /**
     * Roles, databases, passwords (missing ones and those of `rotate`), addresses and bindings: {passwords_set, restart}. A new
     * password waits as <entry>_PENDING until the server has it, so an interrupted run is finished by the next one.
     */
    lapilli::Json apply_roles(const std::vector<std::string>& rotate);

private:
    RunnerContext context() const;
    int port() const;
    lapilli::Json values_of(const std::vector<std::string>& names);
    void set_secret(const std::string& name, const std::string& value);
    /** As the superuser; after an interrupted rotation the waiting password is the one that counts. */
    void run_as_admin(const std::vector<std::string>& passwords, const std::string& script, bool single_transaction);
    std::vector<std::string> write_urls(const std::vector<std::string>& changed);

    SetupDeps deps_;
    Paths paths_;
};

/**
 * Makes `entry` part of a service's env. On a site whose service gets its values from the head office, binding it here would replace
 * all of those, so it becomes a site override there (spec/feature/vault.md).
 */
void bind_to_service(vault::Vault& vault, const std::string& code, const std::string& entry);
/** Writes the shared entry unless it says so already. */
void record_shared(vault::Vault& vault, const std::string& name, const std::string& value, long long now_ms);
/** [{name, set}]: whether the Vault has them, for a status. */
lapilli::Json entry_list(const std::vector<std::string>& names, const lapilli::Json& values);

} // namespace excubitor::local_postgres
