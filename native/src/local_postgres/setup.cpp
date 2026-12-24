// Domain: local-postgres
#include "local_postgres/setup.hpp"

#include "common/json_fields.hpp"
#include "common/node_path.hpp"
#include "local_postgres/archive.hpp"
#include "local_postgres/cluster.hpp"
#include "local_postgres/credentials.hpp"

#include <algorithm>
#include <set>
#include <stdexcept>

namespace excubitor::local_postgres {
namespace {

using lapilli::Json;

const Role& superuser() { return find_role(kSuperuser); }

std::vector<std::string> names_in(const Json& list) {
    std::vector<std::string> names;
    for (const Json& item : list) names.push_back(item.is_string() ? item.get<std::string>() : fields::text_or_empty(item, "name"));
    return names;
}

} // namespace

Paths paths(const env::Reader& env) {
    const auto program_data = env.get("ProgramData");
    const std::string root = env.get("EXCUBITOR_PG_LOCAL_ROOT").value_or(node_path::join(program_data.value_or(env.get("PROGRAMDATA").value_or("C:\\ProgramData")), "LUDIARS/pg-local"));
    const std::string install_dir = node_path::join(root, "bin/" + postgres_release().version);
    return {root, install_dir, node_path::join(install_dir, "pgsql/bin"), node_path::join(root, "data")};
}

void bind_to_service(vault::Vault& vault, const std::string& code, const std::string& entry) {
    const Json status = vault.status();
    const auto add_to = [&](const char* list) {
        const Json* services = fields::member(status, list);
        const Json* own = services == nullptr ? nullptr : fields::member(*services, code.c_str());
        return own == nullptr ? std::vector<std::string>() : names_in(*own);
    };
    std::vector<std::string> bound = add_to("bindings");
    const bool here = !bound.empty() || !vault.source_peer_id();
    std::vector<std::string> names = here ? std::move(bound) : add_to("overrides");
    if (std::find(names.begin(), names.end(), entry) != names.end()) return;
    names.push_back(entry);
    if (here) vault.set_bindings(code, names);
    else vault.set_overrides(code, names);
}

void record_shared(vault::Vault& vault, const std::string& name, const std::string& value, long long now_ms) {
    for (const Json& entry : vault.shared_entries(name)) {
        if (fields::text(entry, "name") == name && fields::text(entry, "value") == value) return;
    }
    vault.set_entry(name, value, "shared", now_ms);
}

Json entry_list(const std::vector<std::string>& names, const Json& values) {
    Json entries = Json::array();
    for (const auto& name : names) {
        Json entry = Json::object();
        entry["name"] = name;
        entry["set"] = values.contains(name);
        entries.push_back(std::move(entry));
    }
    return entries;
}

Setup::Setup(SetupDeps deps) : deps_(std::move(deps)), paths_(paths(*deps_.env)) {}

RunnerContext Setup::context() const {
    RunnerContext context;
    context.bin_dir = paths_.bin_dir;
    context.env = deps_.env;
    context.secret_dir = deps_.secret_dir;
    return context;
}

int Setup::port() const {
    const auto port = deps_.port();
    if (!port) throw std::runtime_error("catalog entry pg-local has no port");
    return *port;
}

Json Setup::values_of(const std::vector<std::string>& names) {
    return deps_.vault->with([&names](vault::Vault& vault) { return vault.values_of(names); });
}

void Setup::set_secret(const std::string& name, const std::string& value) {
    deps_.vault->with([&](vault::Vault& vault) { vault.set_entry(name, value, "secret", deps_.now_ms()); });
}

Json Setup::status() {
    std::vector<std::string> names;
    for (const auto& role : roles()) {
        names.push_back(role.password_entry);
        if (role.url) names.push_back(role.url->entry);
    }
    const Json present = values_of(names);
    Json status = Json::object();
    status["installed"] = path_exists(node_path::join(paths_.bin_dir, "initdb.exe"));
    try {
        status["cluster"] = has_cluster(paths_.data_dir);
    } catch (const std::exception&) {
        // After the provision step this user may not look into it.
        status["cluster"] = nullptr;
    }
    status["port"] = fields::or_null(deps_.port());
    status["entries"] = entry_list(names, present);
    return status;
}

Json Setup::initialize() {
    if (!path_exists(node_path::join(paths_.bin_dir, "initdb.exe"))) throw std::runtime_error("PostgreSQL is not installed; run `npm run local-postgres -- install` first");
    const int port = this->port();
    const std::string& entry = superuser().password_entry;
    // A password may be left from an attempt that failed before initdb was done.
    std::string password = fields::text_or_empty(values_of({entry}), entry.c_str());
    const char* status = "configured";
    if (!has_cluster(paths_.data_dir)) {
        assert_empty_or_missing(paths_.data_dir);
        if (password.empty()) {
            password = generate_password();
            set_secret(entry, password);
        }
        deps_.initdb(context(), paths_.data_dir, password);
        status = "initialized";
    } else if (password.empty()) {
        throw std::runtime_error("a cluster exists but Vault has no " + entry);
    }
    write_cluster_config(paths_.data_dir, port);
    deps_.vault->with([this](vault::Vault& vault) { record_shared(vault, kRoleListEntry, role_list_json(), deps_.now_ms()); });
    return Json{{"status", status}};
}

void Setup::run_as_admin(const std::vector<std::string>& passwords, const std::string& script, bool single_transaction) {
    for (std::size_t i = 0;; ++i) {
        try {
            PsqlScript psql;
            psql.port = port();
            psql.password = passwords[i];
            psql.script = script;
            psql.single_transaction = single_transaction;
            deps_.psql(context(), psql);
            return;
        } catch (const std::exception& error) {
            if (i + 1 >= passwords.size() || std::string(error.what()).find("password authentication failed") == std::string::npos) throw;
        }
    }
}

Json Setup::apply_roles(const std::vector<std::string>& rotate) {
    for (const auto& name : rotate) (void)find_role(name);
    const auto rotates = [&rotate](const Role& role) { return std::find(rotate.begin(), rotate.end(), role.name) != rotate.end(); };
    (void)port();
    std::vector<std::string> names;
    for (const auto& role : roles()) {
        names.push_back(role.password_entry);
        names.push_back(role.pending_entry());
    }
    const Json current = values_of(names);
    const auto value = [&current](const std::string& name) { return fields::text_or_empty(current, name.c_str()); };
    std::vector<std::string> admin;
    for (const auto& name : {superuser().password_entry, superuser().pending_entry()}) {
        if (!value(name).empty()) admin.push_back(value(name));
    }
    if (admin.empty()) throw std::runtime_error("Vault has no " + superuser().password_entry + "; run initialize first");

    run_as_admin(admin, structure_script(), false);

    std::vector<std::pair<std::string, std::string>> changes;
    std::vector<const Role*> written;
    for (const auto& role : roles()) {
        const std::string pending = value(role.pending_entry());
        if (!pending.empty() && !rotates(role)) {
            changes.emplace_back(role.name, pending);
        } else if (rotates(role) || (!role.superuser() && value(role.password_entry).empty())) {
            const std::string password = generate_password();
            set_secret(role.pending_entry(), password);
            written.push_back(&role);
            changes.emplace_back(role.name, password);
        }
    }
    const auto forget = [this](const Role& role) { deps_.vault->with([&role](vault::Vault& vault) { (void)vault.delete_entry(role.pending_entry()); }); };
    if (!changes.empty()) {
        try {
            run_as_admin(admin, password_script(changes), true);
        } catch (const std::exception&) {
            for (const Role* role : written) {
                const std::string earlier = value(role->pending_entry());
                if (earlier.empty()) forget(*role);
                else set_secret(role->pending_entry(), earlier);
            }
            throw;
        }
        for (const auto& [name, password] : changes) {
            const Role& role = find_role(name);
            set_secret(role.password_entry, password);
            forget(role);
        }
    }

    Json result = Json::object();
    std::vector<std::string> changed;
    for (const auto& [name, unused] : changes) changed.push_back(name);
    result["passwords_set"] = changed;
    result["restart"] = write_urls(changed);
    deps_.vault->with([this](vault::Vault& vault) { record_shared(vault, kRoleListEntry, role_list_json(), deps_.now_ms()); });
    return result;
}

std::vector<std::string> Setup::write_urls(const std::vector<std::string>& changed) {
    std::vector<std::string> names;
    for (const auto& role : roles()) {
        if (!role.url) continue;
        names.push_back(role.password_entry);
        names.push_back(role.url->entry);
    }
    const Json values = values_of(names);
    std::set<std::string> restart;
    for (const auto& role : roles()) {
        if (!role.url) continue;
        const std::string url = database_url(role.name, fields::text_or_empty(values, role.password_entry.c_str()), port(), role.url->database);
        const bool moved = fields::text_or_empty(values, role.url->entry.c_str()) != url;
        if (moved) set_secret(role.url->entry, url);
        if (moved || std::find(changed.begin(), changed.end(), role.name) != changed.end()) restart.insert(role.bound_to.begin(), role.bound_to.end());
        for (const auto& code : role.bound_to) {
            deps_.vault->with([&](vault::Vault& vault) { bind_to_service(vault, code, role.url->entry); });
        }
    }
    return {restart.begin(), restart.end()};
}

} // namespace excubitor::local_postgres
