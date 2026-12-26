// Domain: garnet-app
#include "garnet/setup.hpp"

#include "common/json_fields.hpp"
#include "garnet/server.hpp"
#include "garnet/users.hpp"
#include "local_postgres/credentials.hpp"
#include "local_postgres/setup.hpp"

#include <algorithm>
#include <set>
#include <stdexcept>

namespace excubitor::garnet {
namespace {

using lapilli::Json;

std::vector<std::string> entry_names() {
    std::vector<std::string> names{app().hashes_entry};
    for (const auto& user : app().users) {
        names.push_back(user.password_entry);
        names.push_back(user.url_entry);
    }
    return names;
}

} // namespace

Json Setup::status() {
    const auto names = entry_names();
    Json status = Json::object();
    status["installed"] = is_installed(paths(app(), *deps_.env));
    status["port"] = fields::or_null(deps_.port());
    status["entries"] = local_postgres::entry_list(names, deps_.vault->with([&names](vault::Vault& vault) { return vault.values_of(names); }));
    return status;
}

Json Setup::apply_users(const std::vector<std::string>& rotate) {
    for (const auto& name : rotate) (void)find_user(name);
    const auto port = deps_.port();
    if (!port) throw std::runtime_error("catalog entry " + app().code + " has no port");
    return deps_.vault->with([&](vault::Vault& vault) {
        const Json current = vault.values_of(entry_names());
        const auto value = [&current](const std::string& name) { return fields::text_or_empty(current, name.c_str()); };
        /** True when it was another one before. */
        const auto write = [&](const std::string& name, const std::string& text) {
            if (value(name) == text) return false;
            vault.set_entry(name, text, "secret", deps_.now_ms());
            return true;
        };
        std::map<std::string, std::string> passwords;
        std::vector<std::string> generated;
        for (const auto& user : app().users) {
            std::string password = value(user.password_entry);
            if (password.empty() || std::find(rotate.begin(), rotate.end(), user.name) != rotate.end()) {
                password = local_postgres::generate_password();
                (void)write(user.password_entry, password);
                generated.push_back(user.name);
            }
            passwords[user.name] = password;
        }
        std::vector<std::string> restart;
        // The server reads its list only when it starts, so it is the first.
        if (write(app().hashes_entry, hashes_json(app(), passwords))) restart.push_back(app().code);
        local_postgres::bind_to_service(vault, app().code, app().hashes_entry);
        std::set<std::string> services;
        for (const auto& user : app().users) {
            if (write(user.url_entry, local_postgres::kvs_url(user.name, passwords[user.name], *port))) services.insert(user.bound_to.begin(), user.bound_to.end());
            for (const auto& code : user.bound_to) local_postgres::bind_to_service(vault, code, user.url_entry);
        }
        local_postgres::record_shared(vault, kUserListEntry, user_list_json(), deps_.now_ms());
        restart.insert(restart.end(), services.begin(), services.end());
        Json result = Json::object();
        result["passwords_set"] = generated;
        result["restart"] = restart;
        return result;
    });
}

} // namespace excubitor::garnet
