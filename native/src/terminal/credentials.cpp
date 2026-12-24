// Domain: terminal-connections
// @spec Terminal connections
#include "terminal/credentials.hpp"

#include "catalog/zod.hpp"
#include "common/json_fields.hpp"

#include <lapilli/text.hpp>

#include <algorithm>

namespace excubitor::terminal {
namespace {

struct Names {
    std::string username;
    std::string password;
    std::string private_key;
    std::string passphrase;

    explicit Names(std::string id) {
        std::erase(id, '-');
        const std::string prefix = "TERMINAL_" + lapilli::text::ascii_upper(id);
        username = prefix + "_USERNAME";
        password = prefix + "_PASSWORD";
        private_key = prefix + "_PRIVATE_KEY";
        passphrase = prefix + "_PASSPHRASE";
    }
    [[nodiscard]] std::vector<std::string> all() const { return {username, password, private_key, passphrase}; }
};

} // namespace

std::optional<Credentials> parse_credentials(const Json& value) {
    static const zod::SchemaPtr schema = zod::object({{"username", zod::optional(zod::string({.min = 1, .max = 256}))},
                                                      {"password", zod::optional(zod::string({.min = 1, .max = 65536}))},
                                                      {"privateKey", zod::optional(zod::string({.min = 1, .max = 65536}))},
                                                      {"passphrase", zod::optional(zod::string({.max = 65536}))}},
                                                     true);
    zod::Context context;
    const auto parsed = zod::safe_parse(*schema, value, context);
    if (!parsed) return std::nullopt;
    return Credentials{fields::text(*parsed, "username"), fields::text(*parsed, "password"), fields::text(*parsed, "privateKey"), fields::text(*parsed, "passphrase")};
}

void save_credentials(vault::SharedVault& store, const std::string& id, const Credentials& given, long long now_ms) {
    const Names names(id);
    store.with([&](vault::Vault& vault) {
        const auto set = [&](const std::string& name, const std::optional<std::string>& value) {
            if (value) vault.set_entry(name, *value, "secret", now_ms);
        };
        set(names.username, given.username);
        set(names.password, given.password);
        set(names.private_key, given.private_key);
        set(names.passphrase, given.passphrase);
    });
}

void remove_credentials(vault::SharedVault& store, const std::string& id) {
    const Names names(id);
    store.with([&names](vault::Vault& vault) {
        for (const std::string& name : names.all()) vault.delete_entry(name);
    });
}

Credentials resolve_credentials(vault::SharedVault& store, const Profile& profile) {
    const Names names(profile.id);
    const bool by_password = profile.target.auth == "password";
    const auto wanted = by_password ? std::vector{names.username, names.password} : std::vector{names.username, names.private_key, names.passphrase};
    const Json values = store.with([&wanted](vault::Vault& vault) { return vault.values_of(wanted); });
    Credentials out;
    out.username = fields::text_or_empty(values, names.username.c_str());
    if (lapilli::text::js_trim(*out.username).empty()) throw TerminalError("username_missing");
    if (by_password) {
        out.password = fields::text_or_empty(values, names.password.c_str());
        if (out.password->empty()) throw TerminalError("password_missing");
        return out;
    }
    out.private_key = fields::text_or_empty(values, names.private_key.c_str());
    if (out.private_key->empty()) throw TerminalError("private_key_missing");
    out.passphrase = fields::text(values, names.passphrase.c_str());
    return out;
}

Json import_legacy_credentials(vault::SharedVault& store, vault::SharedVault& environment, const std::string& id, long long now_ms) {
    const auto names = Names(id).all();
    const auto result = store.with([&](vault::Vault& vault) {
        const Json values = environment.with([&names](vault::Vault& source) { return source.values_of(names); });
        return vault.import_entries(values, now_ms);
    });
    return Json{{"imported", result.imported.size()}, {"preserved", result.unchanged.size() + result.conflicts.size()}};
}

} // namespace excubitor::terminal
