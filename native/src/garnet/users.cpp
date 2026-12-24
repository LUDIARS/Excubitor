// Domain: garnet-app
// @spec 管制の PC のアプリ用 KVS
#include "garnet/users.hpp"

#include <lapilli/crypto.hpp>
#include <lapilli/json.hpp>
#include <lapilli/text.hpp>

#include <algorithm>
#include <regex>
#include <stdexcept>

namespace excubitor::garnet {
namespace {

using lapilli::Json;

/** Everything but what administers the server or is dangerous (FLUSHALL, KEYS, CONFIG, MONITOR, ...). Lua is off anyway. */
constexpr const char* kPermissions = "+@all -@admin -@dangerous";

} // namespace

const Instance& app() {
    static const Instance kApp{
        "garnet-app", "GARNET_APP_PORT", "EXCUBITOR_GARNET_APP_ROOT", "GARNET_APP_ACL_HASHES",
        {{"concordia", "Concordia; events, presence, rate limits, cache (keys under concordia:)", "GARNET_APP_CONCORDIA_PASSWORD", "CONCORDIA_KVS_URL", {"concordia"}},
         {"revisor", "Revisor; job signals, presence, progress, change notices (keys under revisor:)", "GARNET_APP_REVISOR_PASSWORD", "REVISOR_KVS_URL", {"revisor"}}}};
    return kApp;
}

const Instance& test() {
    static const Instance kTest{
        "garnet-test", "GARNET_TEST_PORT", "EXCUBITOR_GARNET_TEST_ROOT", "GARNET_TEST_ACL_HASHES",
        {{"ludiars_test", "tests started by Excubitor / Revisor; keys under test:<run>:", "GARNET_TEST_PASSWORD", "TEST_KVS_URL", {}}}};
    return kTest;
}

std::string user_list_json() {
    Json list = Json::array();
    for (const auto& user : app().users) {
        Json item = Json::object();
        item["user"] = user.name;
        item["purpose"] = user.purpose;
        item["password_entry"] = user.password_entry;
        item["url_entry"] = user.url_entry;
        item["bound_to"] = user.bound_to;
        item["permissions"] = kPermissions;
        list.push_back(std::move(item));
    }
    return lapilli::json::stringify(list);
}

const User& find_user(const std::string& name) {
    for (const auto& user : app().users) {
        if (user.name == name) return user;
    }
    throw std::runtime_error("unknown KVS user: " + name);
}

std::string hashes_json(const Instance& instance, const std::map<std::string, std::string>& passwords) {
    Json hashes = Json::object();
    for (const auto& user : instance.users) {
        const auto password = passwords.find(user.name);
        if (password == passwords.end() || password->second.empty()) throw std::runtime_error("no password for KVS user " + user.name);
        hashes[user.name] = lapilli::crypto::sha256_hex(password->second);
    }
    return lapilli::json::stringify(hashes);
}

std::string render_acl(const Instance& instance, const std::string& hashes) {
    static const std::regex kHash("[0-9a-f]{64}");
    const auto given = lapilli::json::try_parse(hashes);
    if (!given) throw std::runtime_error("the KVS password hashes are not valid JSON");
    if (!given->is_object()) throw std::runtime_error("the KVS password hashes must be an object");
    std::vector<std::string> names;
    for (const auto& user : instance.users) names.push_back(user.name);
    std::sort(names.begin(), names.end());
    const bool all = std::all_of(names.begin(), names.end(), [&given](const std::string& name) { return given->contains(name); });
    if (!all || given->size() != names.size()) throw std::runtime_error("the KVS password hashes must list exactly: " + lapilli::text::js_join(names, ", "));
    // The one without a password is off.
    std::string acl = "user default off\n";
    for (const auto& user : instance.users) {
        const Json& hash = (*given)[user.name];
        if (!hash.is_string() || !std::regex_match(hash.get<std::string>(), kHash)) throw std::runtime_error("the KVS password hash for " + user.name + " is not a SHA-256 hex");
        acl += "user " + user.name + " on #" + hash.get<std::string>() + " " + kPermissions + "\n";
    }
    return acl;
}

} // namespace excubitor::garnet
