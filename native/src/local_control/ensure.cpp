// Domain: local-control
// @spec Local control operations and test plan
#include "local_control/ensure.hpp"

#include "local_control/activation.hpp"
#include "local_control/client.hpp"

#include <algorithm>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>

namespace excubitor::local_control {
namespace {

using std::chrono::milliseconds;

bool can_reach_supervisor() {
    try {
        RequestInput input;
        input.target = Target::excubitor();
        input.action = "status";
        input.actor = "excubitorctl-bootstrap";
        ClientOptions options;
        options.timeout = milliseconds(500);
        request_local_control(input, options);
        return true;
    } catch (...) {
        return false;
    }
}

std::string recovery_guidance() {
    return "Install the durable service with scripts/install-service.ps1 (Windows) or scripts/install-service.sh "
           "(macOS/Linux), or run \"npm run service\" in a dedicated foreground terminal.";
}

} // namespace

void ensure_local_control_supervisor(const EnsureOptions& options) {
    const auto probe = options.probe ? options.probe : can_reach_supervisor;
    if (probe()) return;

    std::optional<std::string> activation_error;
    try {
        if (options.activate) options.activate();
        else activate_installed_supervisor(ActivationContext{});
    } catch (const std::exception& error) {
        // `/Run` can fail while a starting supervisor is still opening its pipe: probe through the
        // whole deadline before reporting the service manager's error.
        activation_error = error.what();
    }

    const auto sleep = options.sleep ? options.sleep : [](milliseconds ms) { std::this_thread::sleep_for(ms); };
    const auto deadline = std::chrono::steady_clock::now() + options.startup_timeout;
    while (true) {
        if (probe()) return;
        const auto remaining =
            std::chrono::duration_cast<milliseconds>(deadline - std::chrono::steady_clock::now());
        if (remaining.count() <= 0) break;
        sleep(std::min(options.probe_interval, remaining));
    }
    if (activation_error) {
        throw std::runtime_error("local-control supervisor could not be activated by the OS service manager: " +
                                 *activation_error + ". " + recovery_guidance());
    }
    throw std::runtime_error("local-control supervisor was activated but did not become ready within " +
                             std::to_string(options.startup_timeout.count()) + "ms. " + recovery_guidance());
}

} // namespace excubitor::local_control
