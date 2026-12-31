// Domain: scanner
// The Docker Engine API without the docker CLI (src/docker/): the endpoint (`docker.host` of the catalog,
// DOCKER_HOST, the platform default), GET of a JSON document over TCP, a Unix socket or a named pipe, and
// the container list in the shape the scanner and the memory sampler use.
#pragma once

#include "common/env.hpp"

#include <lapilli/json.hpp>

#include <chrono>
#include <functional>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace excubitor::monitor {

struct EngineEndpoint {
    /** Empty for a socket or pipe. */
    std::string host;
    int port = 0;
    std::string socket_path;

    [[nodiscard]] bool tcp() const { return !host.empty(); }
    /** describeEndpoint */
    [[nodiscard]] std::string describe() const;
};

EngineEndpoint default_engine_endpoint(bool windows);
/** parseEngineHost: nullopt when the text is no endpoint; the default for an empty one. */
std::optional<EngineEndpoint> parse_engine_host(const std::string& raw, bool windows);

struct ResolvedEndpoint {
    EngineEndpoint endpoint;
    /** What was given but could not be read (the caller warns). */
    std::optional<std::string> invalid;
};
/** resolveEngineEndpoint(catalog.docker?.host) */
ResolvedEndpoint resolve_engine_endpoint(const lapilli::Json& catalog, const env::Reader& env, bool windows);

class DockerEngineError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

/** engineGetJson: GET /v1.41<path> with one deadline. Throws DockerEngineError. */
lapilli::Json engine_get_json(const EngineEndpoint& endpoint, const std::string& path, std::chrono::milliseconds timeout);

struct DockerContainer {
    std::string id;
    std::vector<std::string> names;
    std::string image;
    std::string state;
    std::string status;
    std::string ports;
};
/** toDockerContainer */
DockerContainer to_docker_container(const lapilli::Json& raw);
/** listContainers: `GET /containers/json?all=1` (8 s). Throws DockerEngineError. */
std::vector<DockerContainer> list_containers(const EngineEndpoint& endpoint);

struct DockerStat {
    std::string name;
    std::string container;
    std::optional<double> used_bytes;
    std::optional<double> limit_bytes;
    std::optional<double> percent;
    std::optional<double> cpu_percent;
};
/** statFromApi: the docker CLI's own formulas. */
DockerStat docker_stat_from_api(const lapilli::Json& raw);
/** sampleDockerStats: every running container by name, four at a time; nullopt when the list failed. */
std::optional<std::map<std::string, DockerStat>> sample_docker_stats(const EngineEndpoint& endpoint,
                                                                     std::chrono::milliseconds timeout = std::chrono::milliseconds(15000));

} // namespace excubitor::monitor
