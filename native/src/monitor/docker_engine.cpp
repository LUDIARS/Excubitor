// Domain: scanner
#include "monitor/docker_engine.hpp"

#include "common/json_fields.hpp"
#include "common/number_text.hpp"
#include "local_control/connection.hpp"
#include "local_control/transport.hpp"
#include "monitor/periodic.hpp"
#include "supervisor/loopback_http.hpp"

#include <lapilli/http/client.hpp>
#include <lapilli/js_math.hpp>
#include <lapilli/text.hpp>
#include <lapilli/url.hpp>

#include <algorithm>
#include <cmath>
#include <mutex>
#include <regex>

namespace excubitor::monitor {
namespace {

using lapilli::Json;
using Clock = std::chrono::steady_clock;

constexpr const char* kApiPrefix = "/v1.41";
constexpr std::size_t kMaxBody = 64u << 20;

std::string text_of(const Json& value, const char* key) { return fields::text_or_empty(value, key); }

/** value?.[a]?.[b]... as a number. */
std::optional<double> number_at(const Json& value, std::initializer_list<const char*> path) {
    const Json* at = &value;
    for (const char* key : path) {
        if (!at->is_object()) return std::nullopt;
        const auto found = at->find(key);
        if (found == at->end()) return std::nullopt;
        at = &*found;
    }
    return at->is_number() ? std::optional<double>(at->get<double>()) : std::nullopt;
}

double round2(double value) { return std::floor(value * 100 + 0.5) / 100; }

std::string number_text(const Json& value) { return value.is_number() ? lapilli::json::stringify(value) : std::string(); }

/** One GET over a Unix socket or a named pipe. */
supervisor::LoopbackResponse socket_get(const std::string& socket_path, const std::string& path, std::chrono::milliseconds timeout) {
    const Clock::time_point deadline = Clock::now() + timeout;
    const auto left = [&deadline] {
        return std::max(std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()), std::chrono::milliseconds(0));
    };
    const auto connection = local_control::connect_endpoint(socket_path, left());
    connection->write_all("GET " + path + " HTTP/1.1\r\nHost: docker\r\nConnection: close\r\n\r\n", left());
    std::string raw;
    std::string why;
    supervisor::LoopbackResponse response;
    while (true) {
        const auto piece = connection->read_some(left());
        if (piece) raw += *piece;
        switch (supervisor::read_http_response(raw, kMaxBody, !piece, response, &why)) {
            case supervisor::HttpProgress::complete: return response;
            case supervisor::HttpProgress::malformed: throw DockerEngineError(why);
            case supervisor::HttpProgress::incomplete: break;
        }
        if (!piece) throw DockerEngineError("closed before completion");
    }
}

} // namespace

std::string EngineEndpoint::describe() const {
    return tcp() ? "tcp://" + host + ":" + std::to_string(port) : socket_path;
}

EngineEndpoint default_engine_endpoint(bool windows) {
    EngineEndpoint endpoint;
    endpoint.socket_path = windows ? "\\\\.\\pipe\\docker_engine" : "/var/run/docker.sock";
    return endpoint;
}

std::optional<EngineEndpoint> parse_engine_host(const std::string& raw, bool windows) {
    const std::string value = lapilli::text::js_trim(raw);
    if (value.empty()) return default_engine_endpoint(windows);
    static const std::regex kTcp6(R"(tcp://\[([0-9a-f:]+)\](?::(\d+))?/?)", std::regex::icase);
    static const std::regex kTcp(R"(tcp://([^/:]+)(?::(\d+))?/?)", std::regex::icase);
    static const std::regex kPipe(R"(npipe://(.+))", std::regex::icase);
    static const std::regex kUnix(R"(unix://(.+))", std::regex::icase);
    std::smatch match;
    if (std::regex_match(value, match, kTcp6) || std::regex_match(value, match, kTcp)) {
        const std::string port_text = match[2].str();
        if (port_text.size() > 6) return std::nullopt;
        const int port = port_text.empty() ? 2375 : require_integer<int>(port_text);
        if (port <= 0 || port > 65535) return std::nullopt;
        EngineEndpoint endpoint;
        endpoint.host = match[1].str();
        endpoint.port = port;
        return endpoint;
    }
    if (std::regex_match(value, match, kPipe)) {
        // docker's own spelling: npipe:////./pipe/docker_engine -> \\.\pipe\docker_engine
        std::string path = match[1].str();
        path.erase(0, std::min(path.find_first_not_of('/'), path.size()));
        std::replace(path.begin(), path.end(), '/', '\\');
        EngineEndpoint endpoint;
        endpoint.socket_path = "\\\\" + path;
        return endpoint;
    }
    if (std::regex_match(value, match, kUnix)) {
        EngineEndpoint endpoint;
        endpoint.socket_path = match[1].str();
        return endpoint;
    }
    return std::nullopt;
}

ResolvedEndpoint resolve_engine_endpoint(const Json& catalog, const env::Reader& env, bool windows) {
    std::string configured;
    if (const auto docker = catalog.find("docker"); docker != catalog.end() && docker->is_object()) {
        configured = lapilli::text::js_trim(text_of(*docker, "host"));
    }
    const std::string from_env = lapilli::text::js_trim(env.get("DOCKER_HOST").value_or(""));
    const auto env_endpoint = parse_engine_host(from_env, windows);
    if (!configured.empty()) {
        if (auto endpoint = parse_engine_host(configured, windows)) return {*endpoint, std::nullopt};
        return {env_endpoint.value_or(default_engine_endpoint(windows)), configured};
    }
    if (!env_endpoint) return {default_engine_endpoint(windows), from_env};
    return {*env_endpoint, std::nullopt};
}

Json engine_get_json(const EngineEndpoint& endpoint, const std::string& path, std::chrono::milliseconds timeout) {
    int status = 0;
    std::string body;
    try {
        if (endpoint.tcp()) {
            lapilli::http::ClientRequest request;
            const bool v6 = endpoint.host.find(':') != std::string::npos;
            request.url = "http://" + (v6 ? "[" + endpoint.host + "]" : endpoint.host) + ":" + std::to_string(endpoint.port) + kApiPrefix + path;
            request.timeout = timeout;
            request.connect_timeout = timeout;
            request.max_body = kMaxBody;
            auto response = lapilli::http::fetch(request);
            status = response.status;
            body = std::move(response.body);
        } else {
            auto response = socket_get(endpoint.socket_path, kApiPrefix + path, timeout);
            status = response.status;
            body = std::move(response.body);
        }
    } catch (const local_control::IdleTimeout&) {
        throw DockerEngineError("GET " + path + " timed out after " + std::to_string(timeout.count()) + "ms");
    } catch (const lapilli::http::FetchError& error) {
        if (error.kind() == lapilli::http::FetchErrorKind::timeout) {
            throw DockerEngineError("GET " + path + " timed out after " + std::to_string(timeout.count()) + "ms");
        }
        throw DockerEngineError(error.what());
    } catch (const DockerEngineError& error) {
        throw DockerEngineError("GET " + path + ": " + error.what());
    } catch (const std::exception& error) {
        throw DockerEngineError(error.what());
    }
    if (status < 200 || status > 299) {
        throw DockerEngineError("GET " + path + " \xE2\x86\x92 " + std::to_string(status) + ": " +
                                lapilli::text::sanitize_utf8(body.substr(0, 200)));
    }
    std::string why;
    auto parsed = lapilli::json::try_parse(lapilli::text::sanitize_utf8(body), {}, &why);
    if (!parsed) throw DockerEngineError("GET " + path + ": invalid JSON (" + why + ")");
    return std::move(*parsed);
}

DockerContainer to_docker_container(const Json& raw) {
    DockerContainer container;
    if (!raw.is_object()) return container;
    container.id = text_of(raw, "Id");
    if (const auto names = raw.find("Names"); names != raw.end() && names->is_array()) {
        for (const Json& name : *names) {
            if (!name.is_string()) continue;
            std::string text = name.get<std::string>();
            if (!text.empty() && text.front() == '/') text.erase(0, 1);
            text = lapilli::text::js_trim(text);
            if (!text.empty()) container.names.push_back(text);
        }
    }
    container.image = text_of(raw, "Image");
    container.state = lapilli::text::ascii_lower(text_of(raw, "State"));
    container.status = text_of(raw, "Status");
    if (const auto ports = raw.find("Ports"); ports != raw.end() && ports->is_array()) {
        for (const Json& port : *ports) {
            if (!port.is_object()) continue;
            const std::string type = port.contains("Type") ? text_of(port, "Type") : "tcp";
            const std::string inner = port.contains("PrivatePort") ? number_text(port["PrivatePort"]) : "";
            if (!container.ports.empty()) container.ports += ", ";
            if (!port.contains("PublicPort") || port["PublicPort"].is_null()) container.ports += inner + "/" + type;
            else {
                container.ports += (port.contains("IP") ? text_of(port, "IP") : "0.0.0.0") + ":" + number_text(port["PublicPort"]) +
                                   "->" + inner + "/" + type;
            }
        }
    }
    return container;
}

std::vector<DockerContainer> list_containers(const EngineEndpoint& endpoint) {
    const Json rows = engine_get_json(endpoint, "/containers/json?all=1", std::chrono::milliseconds(8000));
    std::vector<DockerContainer> containers;
    if (!rows.is_array()) throw DockerEngineError("GET /containers/json?all=1: not a list");
    for (const Json& row : rows) containers.push_back(to_docker_container(row));
    return containers;
}

DockerStat docker_stat_from_api(const Json& raw) {
    DockerStat stat;
    std::string name = text_of(raw, "name");
    if (!name.empty() && name.front() == '/') name.erase(0, 1);
    stat.name = lapilli::text::js_trim(name);
    stat.container = text_of(raw, "id");
    const auto usage = number_at(raw, {"memory_stats", "usage"});
    const auto limit = number_at(raw, {"memory_stats", "limit"});
    auto inactive = number_at(raw, {"memory_stats", "stats", "inactive_file"});
    if (!inactive) inactive = number_at(raw, {"memory_stats", "stats", "total_inactive_file"});
    if (usage) stat.used_bytes = std::max(0.0, *usage - inactive.value_or(0));
    if (limit && *limit > 0) stat.limit_bytes = *limit;
    if (stat.used_bytes && stat.limit_bytes) stat.percent = round2(*stat.used_bytes / *stat.limit_bytes * 100);

    const auto cpu_now = number_at(raw, {"cpu_stats", "cpu_usage", "total_usage"});
    const auto cpu_before = number_at(raw, {"precpu_stats", "cpu_usage", "total_usage"});
    const auto system_now = number_at(raw, {"cpu_stats", "system_cpu_usage"});
    const auto system_before = number_at(raw, {"precpu_stats", "system_cpu_usage"});
    if (cpu_now && cpu_before && system_now && system_before && *system_now - *system_before > 0) {
        const double cpus = number_at(raw, {"cpu_stats", "online_cpus"}).value_or(1);
        stat.cpu_percent = round2(std::max(0.0, *cpu_now - *cpu_before) / (*system_now - *system_before) * cpus * 100);
    }
    return stat;
}

std::optional<std::map<std::string, DockerStat>> sample_docker_stats(const EngineEndpoint& endpoint, std::chrono::milliseconds timeout) {
    std::vector<DockerContainer> running;
    try {
        for (DockerContainer& container : list_containers(endpoint)) {
            if (container.state == "running") running.push_back(std::move(container));
        }
    } catch (const std::exception&) {
        return std::nullopt;
    }
    // Four at a time: the daemon holds each request for about a second (two samples).
    std::vector<std::optional<DockerStat>> stats(running.size());
    for_each_limited(running.size(), 4, [&](std::size_t i) {
        try {
            const std::string path = "/containers/" + lapilli::url::encode_uri_component(running[i].id) + "/stats?stream=false";
            stats[i] = docker_stat_from_api(engine_get_json(endpoint, path, timeout));
        } catch (const std::exception&) {
            // One container's failure only leaves that container out.
        }
    });
    std::map<std::string, DockerStat> by_name;
    for (std::size_t i = 0; i < running.size(); ++i) {
        if (!stats[i]) continue;
        const std::vector<std::string> names = running[i].names.empty() ? std::vector<std::string>{stats[i]->name} : running[i].names;
        for (const std::string& name : names) {
            if (name.empty()) continue;
            by_name[name] = *stats[i];
            by_name[name].name = name;
        }
    }
    return by_name;
}

} // namespace excubitor::monitor
