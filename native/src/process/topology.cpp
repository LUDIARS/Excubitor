// Domain: env-management-and-injection
#include "common/health_port.hpp"
#include "process/topology.hpp"

#include <lapilli/text.hpp>
#include <cmath>

#include <regex>
#include <stdexcept>

namespace excubitor::process {

namespace {

constexpr const char* kDefaultHost = "localhost";

std::string port_string(const Json& service) {
    const auto port = service.find("port");
    if (port == service.end() || port->is_null()) return "";
    if (!port->is_number() || std::trunc(port->get<double>())!=port->get<double>() ||
        port->get<double>()<1 || port->get<double>()>65535) throw std::invalid_argument("invalid catalog port");
    return lapilli::json::number_to_js_string(lapilli::json::js_number_value(*port));
}

bool has_port(const Json& service) {
    const auto port = service.find("port");
    return port != service.end() && !port->is_null();
}

std::string replace_all(std::string text, const std::string& token, const std::string& value) {
    std::size_t at = 0;
    while ((at = text.find(token, at)) != std::string::npos) {
        text.replace(at, token.size(), value);
        at += value.size();
    }
    return text;
}

} // namespace

std::string env_key(const std::string& code) {
    std::string out;
    for (char16_t unit : lapilli::text::to_utf16(code)) {
        char c = unit < 0x80 ? static_cast<char>(unit) : '\0';
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
        const bool keep = (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
        out.push_back(keep ? c : '_');
    }
    return out;
}

std::map<std::string, std::string> parse_topology_hosts(const std::string& raw) {
    static const std::regex kHost("^[A-Za-z0-9.-]{1,253}$");
    std::map<std::string, std::string> hosts;
    for (const std::string& part : lapilli::text::split(raw, ',')) {
        const std::string item = lapilli::text::js_trim(part);
        if (item.empty()) continue;
        std::vector<std::string> fields;
        for (const std::string& field : lapilli::text::split(item, '=')) fields.push_back(lapilli::text::js_trim(field));
        if (fields.size() != 2 || fields[0].empty() || fields[1].empty() || !std::regex_match(fields[1], kHost)) {
            throw std::invalid_argument("EXCUBITOR_TOPOLOGY_HOSTS の項目が不正です: \"" + item + "\" (code=host で指定)");
        }
        hosts[fields[0]] = fields[1];
    }
    return hosts;
}

Json build_topology_env(const Json& catalog, const std::map<std::string, std::string>& hosts) {
    Json env = Json::object();
    auto host_of = [&](const Json& service) {
        const auto found = hosts.find(service["code"].get<std::string>());
        return found == hosts.end() ? std::string(kDefaultHost) : found->second;
    };
    for (const Json& service : catalog["services"]) {
        if (auto h=service.find("health");h!=service.end() && h->is_object()) {
            if (h->value("type","")=="tcp" && !has_port(service) &&
                !service.contains("frontend_port") && !service.contains("backend_port") &&
                (!service.contains("ports") || service.at("ports").empty()))
                throw std::invalid_argument("TCP health requires a catalog port");
            if (h->value("type","")=="http")
                (void)explicit_health_port(h->value("url",""));
        }
        if (!has_port(service)) continue;
        const std::string key = env_key(service["code"].get<std::string>());
        const std::string port = port_string(service);
        if (env.contains(key+"_PORT") && env.at(key+"_PORT")!=port)
            throw std::invalid_argument("conflicting catalog port keys");
        env[key + "_PORT"] = port;
        env[key + "_URL"] = "http://" + host_of(service) + ":" + port;
    }
    for (const Json& service : catalog["services"]) {
        const auto provides = service.find("provides");
        if (provides == service.end()) continue;
        const std::string port = port_string(service);
        const std::string host = host_of(service);
        for (const auto& [name, templ] : provides->items()) {
            const auto pattern=templ.get<std::string>();
            if (port.empty() && pattern.find("${port}")!=std::string::npos)
                throw std::invalid_argument("missing catalog port in provides");
            const auto value=replace_all(replace_all(pattern, "${port}", port), "${host}", host);
            if (name.ends_with("_PORT") && env.contains(name) && env.at(name)!=value)
                throw std::invalid_argument("conflicting provided port");
            env[name]=value;
        }
    }
    return env;
}

Json topology_from_catalog(const Json& catalog, const env::Reader& env, std::vector<std::string>& warnings) {
    std::map<std::string, std::string> hosts;
    try {
        hosts = parse_topology_hosts(env.get("EXCUBITOR_TOPOLOGY_HOSTS").value_or(""));
    } catch (const std::invalid_argument& error) {
        warnings.push_back(std::string("topology host override ignored: ") + error.what());
    }
    return build_topology_env(catalog, hosts);
}

} // namespace excubitor::process
