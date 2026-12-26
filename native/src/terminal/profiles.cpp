// Domain: terminal-connections
// @spec Terminal connections
#include "terminal/profiles.hpp"

#include "catalog/zod.hpp"
#include "common/private_file.hpp"
#include "netwatch/address.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/text.hpp>

#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>

#include <algorithm>
#include <filesystem>
#include <future>
#include <memory>
#include <thread>

namespace excubitor::terminal {
namespace {

bool is_name_character(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'); }

constexpr std::size_t kMostBytes = 16 * 1024 * 1024;

/** An address, or letters, digits, '.' and '-' that begin and end with a letter or digit. */
bool is_host(const Json& value) {
    const std::string& host = value.get_ref<const std::string&>();
    if (netwatch::ip_family(host) != 0) return true;
    return is_name_character(host.front()) && is_name_character(host.back()) &&
           std::all_of(host.begin(), host.end(), [](char c) { return is_name_character(c) || c == '.' || c == '-'; });
}

/** External connections require SSH keys. */
bool may_use_auth(const Json& value) { return value["network"] != "external" || value["auth"] == "key"; }

zod::SchemaPtr host_schema() { return zod::refined(zod::string({.min = 1, .max = 253, .trim = true}), is_host, "Invalid hostname or IP address"); }
zod::SchemaPtr port_schema() { return zod::number({.integer = true, .min = 1, .max = 65535}); }

const zod::Schema& target_schema() {
    static const zod::SchemaPtr schema = zod::refined(zod::object({{"host", host_schema()},
                                                                   {"port", zod::with_default(port_schema(), 22)},
                                                                   {"network", zod::enumeration({"private", "external"})},
                                                                   {"auth", zod::enumeration({"password", "key"})}},
                                                                  true),
                                                      may_use_auth, "External connections require SSH keys");
    return *schema;
}

const zod::Schema& profile_schema() {
    static const zod::SchemaPtr schema =
        zod::refined(zod::object({{"id", zod::string({.pattern = "^[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}$"})},
                                  {"serverName", zod::string({.min = 1, .max = 100, .trim = true})},
                                  {"host", host_schema()},
                                  {"port", port_schema()},
                                  {"network", zod::enumeration({"private", "external"})},
                                  {"auth", zod::enumeration({"password", "key"})},
                                  {"hostKey", zod::string({.pattern = "^SHA256:[A-Za-z0-9+/]{43}$"})}},
                                 true),
                     may_use_auth, "External connections require SSH keys");
    return *schema;
}

Target target_of(const Json& value) {
    return {value["host"].get<std::string>(), value["port"].get<int>(), value["network"].get<std::string>(), value["auth"].get<std::string>()};
}

} // namespace

Json Profile::to_json() const {
    return Json{{"id", id},   {"serverName", server_name}, {"host", target.host}, {"port", target.port}, {"network", target.network}, {"auth", target.auth},
                {"hostKey", host_key}};
}

std::optional<Target> parse_target(const Json& value) {
    zod::Context context;
    const auto parsed = zod::safe_parse(target_schema(), value, context);
    return parsed ? std::optional(target_of(*parsed)) : std::nullopt;
}

std::optional<Profile> parse_profile(const Json& value) {
    zod::Context context;
    const auto parsed = zod::safe_parse(profile_schema(), value, context);
    if (!parsed) return std::nullopt;
    return Profile{(*parsed)["id"].get<std::string>(), (*parsed)["serverName"].get<std::string>(), target_of(*parsed), (*parsed)["hostKey"].get<std::string>()};
}

bool is_private_address(const std::string& address) {
    const auto range = netwatch::parse_cidr(address);
    if (!range || address.find('/') != std::string::npos) return false;
    static constexpr const char* kPrivate[] = {"10.0.0.0/8", "172.16.0.0/12", "192.168.0.0/16", "100.64.0.0/10", "fc00::/7"};
    return std::any_of(std::begin(kPrivate), std::end(kPrivate), [&range](const char* network) { return netwatch::overlaps(*netwatch::parse_cidr(network), *range); });
}

std::vector<std::string> within(std::chrono::milliseconds limit, const Resolver& resolver, const std::string& host) {
    // The system's own look-up cannot be stopped: its thread is left behind, with everything it needs.
    auto look = std::make_shared<std::packaged_task<std::vector<std::string>()>>([resolver, host] { return resolver(host); });
    auto found = look->get_future();
    std::thread([look] { (*look)(); }).detach();
    if (found.wait_for(limit) != std::future_status::ready) throw std::runtime_error("the name was not found in time");
    return found.get();
}

std::vector<std::string> system_addresses(const std::string& host) {
    const Resolver look = [](const std::string& name) {
        boost::asio::io_context io;
        boost::asio::ip::tcp::resolver resolver(io);
        std::vector<std::string> out;
        for (const auto& entry : resolver.resolve(name, "")) {
            const std::string address = entry.endpoint().address().to_string();
            if (std::find(out.begin(), out.end(), address) == out.end()) out.push_back(address);
        }
        return out;
    };
    return within(kLookUp, look, host);
}

std::string resolve_address(const Target& target, const Resolver& resolver) {
    if (target.auth == "password" && target.network != "private") throw TerminalError("external_requires_key");
    std::vector<std::string> addresses;
    try {
        addresses = netwatch::ip_family(target.host) != 0 ? std::vector<std::string>{target.host} : resolver(target.host);
    } catch (const std::exception&) {
        throw TerminalError("dns_failed");
    }
    if (addresses.empty() || !std::all_of(addresses.begin(), addresses.end(), [](const std::string& address) { return netwatch::ip_family(address) != 0; })) {
        throw TerminalError("dns_failed");
    }
    // Mixed public and private answers cannot gain the password's permission by taking only the private one.
    if (target.network == "private" && !std::all_of(addresses.begin(), addresses.end(), is_private_address)) throw TerminalError("not_lan_or_vpn");
    return addresses.front();
}

std::vector<Profile> ProfileStore::list() const {
    std::error_code ec;
    if (!std::filesystem::exists(lapilli::fs::from_utf8(path_), ec)) return {};
    const Json document = lapilli::json::parse(lapilli::fs::read_file_or_throw(lapilli::fs::from_utf8(path_), kMostBytes));
    if (!document.is_object() || document.value("version", Json()) != 1 || !document.contains("profiles") || !document["profiles"].is_array()) {
        throw std::runtime_error("terminal-connections.json is broken");
    }
    std::vector<Profile> out;
    for (const Json& value : document["profiles"]) {
        auto profile = parse_profile(value);
        if (!profile) throw std::runtime_error("terminal-connections.json holds a broken profile");
        out.push_back(std::move(*profile));
    }
    return out;
}

std::optional<Profile> ProfileStore::get(const std::string& id) const {
    for (auto& profile : list()) {
        if (profile.id == id) return profile;
    }
    return std::nullopt;
}

void ProfileStore::put(const Profile& profile) const {
    std::vector<Profile> all = list();
    std::erase_if(all, [&profile](const Profile& other) { return other.id == profile.id; });
    all.push_back(profile);
    write(all);
}

void ProfileStore::remove(const std::string& id) const {
    std::vector<Profile> all = list();
    std::erase_if(all, [&id](const Profile& profile) { return profile.id == id; });
    write(all);
}

void ProfileStore::write(const std::vector<Profile>& profiles) const {
    Json document = Json::object();
    document["version"] = 1;
    document["profiles"] = Json::array();
    for (const Profile& profile : profiles) document["profiles"].push_back(profile.to_json());
    replace_private_file(path_, document.dump(2));
}

} // namespace excubitor::terminal
