// Domain: env-management-and-injection
#include "process/public_env.hpp"

#include "common/json_fields.hpp"
#include "common/runtime_env.hpp"

#include <lapilli/text.hpp>
#include <lapilli/url.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <functional>
#include <span>
#include <string_view>
#include <system_error>

namespace excubitor::process {
namespace {

using lapilli::Json;

constexpr std::string_view kDigits = "0123456789";
constexpr std::string_view kLower = "abcdefghijklmnopqrstuvwxyz";
constexpr std::string_view kUpper = "ABCDEFGHIJKLMNOPQRSTUVWXYZ";

bool is_made_of(std::string_view text, std::string_view extra, std::size_t max) {
    return !text.empty() && text.size() <= max && std::ranges::all_of(text, [extra](char c) {
        return kDigits.contains(c) || kLower.contains(c) || kUpper.contains(c) || extra.contains(c);
    });
}

bool is_port(std::string_view text) {
    unsigned value = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    return error == std::errc{} && end == text.data() + text.size() && value >= 1 && value <= 65535;
}

bool ends_with_any(const std::string& name, std::span<const std::string_view> endings) {
    return std::ranges::any_of(endings, [&name](std::string_view ending) { return name.size() > ending.size() && name.ends_with(ending); });
}

/** Neither a word for a secret, nor a name with a meaning of its own (per run, authority, the process's own). */
bool may_be_public(const std::string& name) {
    static constexpr auto kSecretWords = std::to_array<std::string_view>(
        {"TOKEN", "KEY", "SECRET", "PASSWORD", "PASSWD", "PASSPHRASE", "PWD", "CREDENTIAL", "PRIVATE", "COOKIE", "SESSION",
         "WEBHOOK", "DSN", "DATABASE_URL", "REDIS_URL"});
    return name == runtime_env::upper(name) && !is_vault_only_name(name) &&
           std::ranges::none_of(kSecretWords, [&name](std::string_view word) { return name.contains(word); }) &&
           runtime_env::injectable(name) && !runtime_env::reserved(name) && !runtime_env::authority(name);
}

/** A web address with no user, query or fragment; without `path`, not even a path (a hook's secret can be one). */
bool is_plain_url(const std::string& text, bool path) {
    static constexpr auto kSchemes = std::to_array<std::string_view>({"http:", "https:", "ws:", "wss:"});
    if (text.size() > 2048 || text.find_first_of("@?#\\ \t\r\n") != std::string::npos) return false;
    const auto url = lapilli::url::parse(text);
    return url && std::ranges::find(kSchemes, url->protocol) != kSchemes.end() && !url->hostname.empty() &&
           (path || url->pathname == "/");
}

/** Whether a catalog value has the form that the end of the name promises. */
bool fits(const std::string& name, const std::string& value) {
    static constexpr auto kPagePath = std::to_array<std::string_view>({"_PUBLIC_URL", "_FRONTEND_URL"});
    if (name.ends_with("_PORT")) return is_port(value);
    if (name.ends_with("_HOST")) return is_made_of(value, ".-_:[]", 255);
    if (name.ends_with("_ENV")) return is_made_of(value, "-_", 32);
    return is_plain_url(value, ends_with_any(name, kPagePath));
}

/** Excubitor's own values are public by declaration; only a credential inside an address is looked for. */
bool is_clean(const std::string& value) {
    if (value.find('\0') != std::string::npos || value.contains('@')) return false;
    return !value.contains("://") || is_plain_url(value, true);
}

/** The service says itself that the name is a secret or handed over per run. */
bool is_declared_secret(const Json& service, const std::string& name) {
    if (const Json* tokens = fields::member(service, "ephemeral_env"); tokens != nullptr && tokens->contains(name)) return true;
    for (const Json& request : fields::list(service, "requires_secret")) {
        const Json& keys = fields::list(request, "keys");
        if (std::ranges::find(keys, Json(name)) != keys.end()) return true;
    }
    const Json* credentials = fields::member(service, "cernere_launch_credentials");
    return credentials != nullptr && (fields::text_or_empty(*credentials, "issuer_client_id_env") == name ||
                                      fields::text_or_empty(*credentials, "issuer_client_secret_env") == name);
}

} // namespace

bool is_vault_only_name(const std::string& name) {
    static constexpr auto kNames = std::to_array<std::string_view>(
        {"WEBAUTHN_RP_ID", "WEBAUTHN_ORIGINS", "DATABASE_URL", "REDIS_URL", "JWT_SECRET"});
    static constexpr auto kEndings = std::to_array<std::string_view>(
        {"_PRIVATE_KEY", "_SECRET_KEY", "_SERVICE_LINK_KEY", "_SESSION_KEY", "_RECOVERY_CODE_KEY"});
    const auto key = runtime_env::upper(name);
    return std::ranges::find(kNames, key) != kNames.end() ||
           std::ranges::any_of(kEndings, [&key](std::string_view ending) { return key.ends_with(ending); });
}

bool is_public_setting_name(const std::string& name) {
    static constexpr auto kEndings = std::to_array<std::string_view>({"_HOST", "_PORT", "_ENV", "_URL"});
    return ends_with_any(name, kEndings) && may_be_public(name);
}

Json provided_env(const Json& global_env, const Json& topology) {
    Json out = Json::object();
    for (const Json& source : {std::cref(global_env), std::cref(topology)}) {
        if (!source.is_object()) continue;
        for (const auto& [name, value] : source.items()) out[name] = value;
    }
    return out;
}

PublicValue public_value(const Json& service, const Json& provided, const std::string& name) {
    using State = PublicValue::State;
    if (!may_be_public(name) || is_declared_secret(service, name)) return {};
    const Json* env = fields::member(service, "env");
    const bool own = env != nullptr && env->contains(name);
    if (own && !is_public_setting_name(name)) return {};
    const auto value = fields::text(own ? *env : provided, name.c_str());
    if (!value || lapilli::text::js_trim(*value).empty()) return {};
    const bool usable = own ? fits(name, *value) : is_clean(*value);
    return usable ? PublicValue{State::usable, *value} : PublicValue{State::refused, {}};
}

} // namespace excubitor::process
