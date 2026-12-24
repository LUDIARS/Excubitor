// Domain: local-postgres
// @spec 管制の PC の Postgres
// The roles and databases of the control DB (src/local-postgres/roles.ts, role-sql.ts). Only `postgres` is a superuser, and only
// Excubitor's own setup uses it. Every password is made by Excubitor and kept in the Vault.
#pragma once

#include <lapilli/json.hpp>

#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace excubitor::local_postgres {

inline constexpr const char* kSuperuser = "postgres";
/** Shared (not secret) Vault entry with the roles' names and purposes. */
inline constexpr const char* kRoleListEntry = "PG_LOCAL_ROLES";

struct RoleUrl {
    std::string entry;
    std::string database;
};

struct Role {
    std::string name;
    std::string purpose;
    /** Vault secret with the password. */
    std::string password_entry;
    std::vector<std::string> member_of = {};
    /** Vault secret with its address, and the database that points at. */
    std::optional<RoleUrl> url = std::nullopt;
    /** The services that get the address as env. */
    std::vector<std::string> bound_to = {};

    [[nodiscard]] bool superuser() const { return name == kSuperuser; }
    /** Vault secret with a password that is being set on the server. */
    [[nodiscard]] std::string pending_entry() const { return password_entry + "_PENDING"; }
};

struct DatabaseDef {
    std::string name;
    /** Empty: the one initdb makes (`postgres`). */
    std::string owner;
    /** Who else may connect. PUBLIC may not. */
    std::vector<std::string> connect;
};

const std::vector<Role>& roles();
const std::vector<DatabaseDef>& databases();
/** Throws "unknown role: ..." */
const Role& find_role(const std::string& name);
std::string role_list_json();

/** A plain lowercase name, fit to stand in SQL as it is. Throws for any other. */
const std::string& identifier(const std::string& name);
/** Who may connect to a database. */
std::vector<std::string> database_access_statements(const DatabaseDef& database);
/** Roles and databases, for psql without a transaction (CREATE DATABASE); can be run again, holds no password. */
std::string structure_script();
/** Sets passwords as SCRAM verifiers made here; for one transaction. */
std::string password_script(const std::vector<std::pair<std::string, std::string>>& passwords);

} // namespace excubitor::local_postgres
