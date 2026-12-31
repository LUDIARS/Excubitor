// Domain: local-control
// controlDockerCompose (control/docker-compose.ts, compose-version-override.ts): `docker compose`
// up -d / stop / up -d --force-recreate --no-deps for the service's compose_file and its
// `services`. Start and restart add a short-lived override file that puts the service version
// (EXCUBITOR_SERVICE_VERSION and VITE_EXCUBITOR_SERVICE_VERSION) into every container of the
// project; its path is shown as <runtime-version-override>. The command has a 30 second deadline
// and each output keeps its last 64 KiB.
#pragma once

#include "process/service_spawn.hpp"
#include "supervisor/control_result.hpp"

#include <lapilli/json.hpp>

#include <chrono>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace excubitor::supervisor {

constexpr std::chrono::milliseconds kDockerControlTimeout{30000};
constexpr std::size_t kDockerOutputLimitBytes = 64 * 1024;

struct ComposeDeps {
    /** lapilli::process::run when empty. */
    CommandRunner run;
    /** os.tmpdir() when empty. */
    std::function<std::filesystem::path()> temp_root;
};

/** The service names in the compose file (its `services` mapping). Throws with Node's messages. */
std::vector<std::string> compose_service_names(const lapilli::Json& service, const std::string& compose_file);

/** renderOverride. */
std::string render_compose_override(const std::vector<std::string>& service_names, const std::string& version);

/**
 * controlDockerCompose. `env` is added to the docker CLI's environment; start and restart need
 * EXCUBITOR_SERVICE_VERSION in it. Throws for a wrong runtime, no compose_file, no version, or an
 * override that cannot be made or removed (Node's messages).
 */
ControlResult control_docker_compose(const lapilli::Json& service, const std::string& action, const process::EnvList& env,
                                     const ComposeDeps& deps = {});

/** The bounded text of one docker output (capturedText): trimmed, the last 64 KiB, marked when cut. */
std::string captured_docker_text(const std::string& output, bool truncated);

} // namespace excubitor::supervisor
