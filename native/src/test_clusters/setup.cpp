// Domain: test-clusters
#include "test_clusters/setup.hpp"

#include "common/json_fields.hpp"
#include "garnet/users.hpp"
#include "local_postgres/credentials.hpp"
#include "local_postgres/setup.hpp"
#include "test_clusters/pg_test.hpp"

#include <algorithm>
#include <stdexcept>

namespace excubitor::test_clusters {
namespace {

using lapilli::Json;

/** What gets the addresses. Revisor hands them only to the registered tests that need a DB. */
const std::vector<std::string> kUrlServices{"revisor"};
/** Shared (not secret) Vault entry with the accounts' names. */
constexpr const char* kAccountListEntry = "TEST_CLUSTERS_ACCOUNTS";
constexpr const char* kPasswordEntry = "PG_TEST_PASSWORD";
constexpr const char* kUrlEntry = "TEST_DATABASE_URL";

struct Account {
    std::string cluster;
    std::string account;
    std::string rights;
    std::string password_entry;
    /** What the cluster gets instead of the password. */
    std::string server_entry;
    std::string url_entry;
};

const std::vector<Account>& accounts() {
    static const std::vector<Account> kAccounts{
        {kPgTestCode, kRole, "LOGIN CREATEDB; not superuser, no CREATEROLE / REPLICATION / BYPASSRLS, no server file or program roles", kPasswordEntry, kVerifierEntry, kUrlEntry},
        {garnet::test().code, garnet::test().users[0].name, "+@all -@admin -@dangerous; keys under test:<run>:", garnet::test().users[0].password_entry,
         garnet::test().hashes_entry, garnet::test().users[0].url_entry},
    };
    return kAccounts;
}

std::string account_list_json() {
    Json list = Json::array();
    for (const auto& account : accounts()) {
        Json item = Json::object();
        item["cluster"] = account.cluster;
        item["account"] = account.account;
        item["rights"] = account.rights;
        item["password_entry"] = account.password_entry;
        item["server_entry"] = account.server_entry;
        item["url_entry"] = account.url_entry;
        Json bound = Json::object();
        bound[account.server_entry] = std::vector<std::string>{account.cluster};
        bound[account.url_entry] = kUrlServices;
        item["bound_to"] = std::move(bound);
        list.push_back(std::move(item));
    }
    return lapilli::json::stringify(list);
}

std::vector<std::string> entry_names() {
    std::vector<std::string> names;
    for (const auto& account : accounts()) names.insert(names.end(), {account.password_entry, account.server_entry, account.url_entry});
    return names;
}

} // namespace

Json Setup::status() {
    const auto names = entry_names();
    Json status = Json::object();
    status["ports"] = Json::object();
    for (const auto& account : accounts()) status["ports"][account.cluster] = fields::or_null(deps_.port(account.cluster));
    status["entries"] = local_postgres::entry_list(names, deps_.vault->with([&names](vault::Vault& vault) { return vault.values_of(names); }));
    return status;
}

Json Setup::apply_credentials(const std::vector<std::string>& rotate) {
    std::vector<int> ports;
    for (const auto& account : accounts()) {
        const auto port = deps_.port(account.cluster);
        if (!port) throw std::runtime_error("catalog entry " + account.cluster + " has no port");
        ports.push_back(*port);
    }
    return deps_.vault->with([&](vault::Vault& vault) {
        const Json current = vault.values_of(entry_names());
        const auto value = [&current](const std::string& name) { return fields::text_or_empty(current, name.c_str()); };
        const auto set = [&](const std::string& name, const std::string& text) { vault.set_entry(name, text, "secret", deps_.now_ms()); };
        std::vector<std::string> generated;
        std::vector<std::string> restart;
        bool addresses_moved = false;
        for (std::size_t i = 0; i < accounts().size(); ++i) {
            const Account& account = accounts()[i];
            const bool postgres = account.cluster == kPgTestCode;
            std::string password = value(account.password_entry);
            if (password.empty() || std::find(rotate.begin(), rotate.end(), account.cluster) != rotate.end()) {
                password = local_postgres::generate_password();
                set(account.password_entry, password);
                generated.push_back(account.cluster);
            }
            // A verifier has a salt of its own: one that fits the password stays.
            const std::string held = value(account.server_entry);
            const std::string hash = postgres ? held : garnet::hashes_json(garnet::test(), {{account.account, password}});
            if (postgres ? !local_postgres::verifier_matches(held, password) : held != hash) {
                set(account.server_entry, postgres ? local_postgres::scram_verifier(password) : hash);
                restart.push_back(account.cluster);
            }
            local_postgres::bind_to_service(vault, account.cluster, account.server_entry);
            const std::string url = postgres ? local_postgres::database_url(account.account, password, ports[i], kMaintenanceDatabase)
                                             : local_postgres::kvs_url(account.account, password, ports[i]);
            if (value(account.url_entry) != url) {
                set(account.url_entry, url);
                addresses_moved = true;
            }
        }
        for (const auto& code : kUrlServices) {
            for (const auto& account : accounts()) local_postgres::bind_to_service(vault, code, account.url_entry);
            if (addresses_moved) restart.push_back(code);
        }
        local_postgres::record_shared(vault, kAccountListEntry, account_list_json(), deps_.now_ms());
        // The clusters come first: they read what they check a password with only when they start.
        Json result = Json::object();
        result["passwords_set"] = generated;
        result["restart"] = restart;
        return result;
    });
}

} // namespace excubitor::test_clusters
