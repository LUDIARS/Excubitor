// Domain: local-postgres
// @spec 管制の PC の Postgres
#include "local_postgres/roles.hpp"

#include "local_postgres/credentials.hpp"

#include <algorithm>
#include <regex>
#include <stdexcept>

namespace excubitor::local_postgres {
namespace {

using lapilli::Json;

/** For text that is one of this file's names or a verifier. */
std::string literal(const std::string& text) {
    std::string out = "'";
    for (const char c : text) out += c == '\'' ? std::string("''") : std::string(1, c);
    return out + "'";
}

} // namespace

const std::vector<Role>& roles() {
    static const std::vector<Role> kRoles{
        {kSuperuser, "superuser; used only by Excubitor setup (roles, databases, password rotation)", "PG_LOCAL_POSTGRES_PASSWORD"},
        {"concordia_app", "Concordia; owns database concordia", "PG_LOCAL_CONCORDIA_APP_PASSWORD", {}, RoleUrl{"CONCORDIA_DATABASE_URL", "concordia"}, {"concordia"}},
        {"revisor_app", "Revisor; owns database revisor", "PG_LOCAL_REVISOR_APP_PASSWORD", {}, RoleUrl{"REVISOR_DATABASE_URL", "revisor"}, {"revisor"}},
        {"backup_reader", "nightly pg_dump; reads every table (pg_read_all_data), writes nothing", "PG_LOCAL_BACKUP_READER_PASSWORD", {"pg_read_all_data"},
         RoleUrl{"PG_LOCAL_BACKUP_READER_URL", "postgres"}, {"pg-backup"}},
        {"db_maintainer", "nightly CHECKPOINT (pg_checkpoint); VACUUM FULL runs as the table owner", "PG_LOCAL_DB_MAINTAINER_PASSWORD", {"pg_checkpoint"},
         RoleUrl{"PG_LOCAL_DB_MAINTAINER_URL", "postgres"}},
    };
    return kRoles;
}

const std::vector<DatabaseDef>& databases() {
    static const std::vector<DatabaseDef> kDatabases{
        {"concordia", "concordia_app", {"backup_reader"}},
        {"revisor", "revisor_app", {"backup_reader"}},
        {"postgres", "", {"backup_reader", "db_maintainer"}},
    };
    return kDatabases;
}

const Role& find_role(const std::string& name) {
    for (const auto& role : roles()) {
        if (role.name == name) return role;
    }
    throw std::runtime_error("unknown role: " + name);
}

std::string role_list_json() {
    Json list = Json::array();
    for (const auto& role : roles()) {
        Json item = Json::object();
        item["role"] = role.name;
        item["purpose"] = role.purpose;
        item["password_entry"] = role.password_entry;
        if (role.url) {
            item["url_entry"] = role.url->entry;
            item["database"] = role.url->database;
        }
        if (!role.bound_to.empty()) item["bound_to"] = role.bound_to;
        list.push_back(std::move(item));
    }
    return lapilli::json::stringify(list);
}

const std::string& identifier(const std::string& name) {
    static const std::regex kName("[a-z_][a-z0-9_]{0,62}");
    if (!std::regex_match(name, kName)) throw std::runtime_error("unexpected identifier: " + name);
    return name;
}

std::vector<std::string> database_access_statements(const DatabaseDef& database) {
    const std::string& name = identifier(database.name);
    std::vector<std::string> out{"REVOKE CONNECT, TEMPORARY ON DATABASE " + name + " FROM PUBLIC;"};
    std::vector<std::string> allowed = database.connect;
    if (!database.owner.empty()) {
        out.push_back("ALTER DATABASE " + name + " OWNER TO " + identifier(database.owner) + ";");
        allowed.insert(allowed.begin(), database.owner);
    }
    for (const auto& role : allowed) out.push_back("GRANT CONNECT ON DATABASE " + name + " TO " + identifier(role) + ";");
    return out;
}

std::string structure_script() {
    std::string script;
    for (const auto& role : roles()) {
        if (role.superuser()) continue;
        const std::string& name = identifier(role.name);
        script += "DO $$ BEGIN IF NOT EXISTS (SELECT 1 FROM pg_roles WHERE rolname = " + literal(name) + ") THEN CREATE ROLE " + name + " LOGIN; END IF; END $$;\n";
        script += "ALTER ROLE " + name + " LOGIN NOSUPERUSER NOCREATEDB NOCREATEROLE NOREPLICATION NOBYPASSRLS INHERIT;\n";
        for (const auto& group : role.member_of) script += "GRANT " + identifier(group) + " TO " + name + ";\n";
    }
    for (const auto& database : databases()) {
        if (database.owner.empty()) continue;
        const std::string create = "CREATE DATABASE " + identifier(database.name) + " OWNER " + identifier(database.owner) +
                                   " TEMPLATE template0 ENCODING 'UTF8' LOCALE_PROVIDER builtin BUILTIN_LOCALE 'C.UTF-8' LOCALE 'C'";
        script += "SELECT " + literal(create) + " WHERE NOT EXISTS (SELECT 1 FROM pg_database WHERE datname = " + literal(database.name) + ")\n\\gexec\n";
    }
    for (const auto& database : databases()) {
        for (const auto& statement : database_access_statements(database)) script += statement + "\n";
    }
    return script;
}

std::string password_script(const std::vector<std::pair<std::string, std::string>>& passwords) {
    std::string script;
    for (const auto& [role, password] : passwords) script += "ALTER ROLE " + identifier(role) + " PASSWORD " + literal(scram_verifier(password)) + ";\n";
    return script;
}

} // namespace excubitor::local_postgres
