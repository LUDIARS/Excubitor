// Domain: garnet-app
// The users of the KVSs this PC runs itself and the access list Garnet reads (src/garnet-app/users.ts, acl.ts, src/garnet-test/
// users.ts). Garnet gets SHA-256 hashes only. Its list has no key patterns, so a user limits commands, not keys: each service keeps
// to its own key prefix.
#pragma once

#include <map>
#include <string>
#include <vector>

namespace excubitor::garnet {

struct User {
    std::string name;
    std::string purpose;
    /** Vault secrets with the password and the address. */
    std::string password_entry;
    std::string url_entry;
    /** The services that get the address as env. */
    std::vector<std::string> bound_to;
};

/** One of the two instances. */
struct Instance {
    /** Catalog code, launcher name. */
    std::string code;
    /** The catalog's port as Excubitor passes it: GARNET_APP_PORT */
    std::string port_env;
    /** Another place for its folder. */
    std::string root_env;
    /** Vault secret with the users' hashes as JSON, bound to the instance. */
    std::string hashes_entry;
    std::vector<User> users;
};
/** garnet-app: Concordia and Revisor. */
const Instance& app();
/** garnet-test: the tests Excubitor and Revisor start. */
const Instance& test();

/** Shared (not secret) Vault entry with the names and purposes of garnet-app's users. */
inline constexpr const char* kUserListEntry = "GARNET_APP_USERS";
std::string user_list_json();
/** Throws "unknown KVS user: ..." */
const User& find_user(const std::string& name);

/** {"<user>": "<sha256>", ...}. Throws when a password is missing. */
std::string hashes_json(const Instance& instance, const std::map<std::string, std::string>& passwords);
/**
 * The access list from the hashes: exactly the instance's users with a SHA-256 each, so that a Vault value cannot add a user or a
 * rule. Throws without quoting the value.
 */
std::string render_acl(const Instance& instance, const std::string& hashes);

} // namespace excubitor::garnet
