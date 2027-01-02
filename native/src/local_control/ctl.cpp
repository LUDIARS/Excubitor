// Domain: local-control
#include "local_control/ctl.hpp"
#include "common/startup_diagnostic.hpp"

#include "lapilli/js_math.hpp"
#include "lapilli/text.hpp"
#include "local_control/client.hpp"
#include "local_control/ensure.hpp"

#include <algorithm>
#include <optional>

namespace excubitor::local_control {
namespace {

struct Command {
    Target target;
    std::string action;
};

std::optional<Command> parse_command(const std::vector<std::string>& positional) {
    if (positional.empty()) return std::nullopt;
    const std::string& scope = positional[0];
    if (scope == "service" && positional.size() == 3) {
        // `if (code && action)`: an empty code is falsy.
        if (!positional[1].empty() && is_known_action(positional[2])) {
            return Command{Target::service(positional[1]), positional[2]};
        }
    }
    if (scope == "excubitor" && positional.size() == 2 && is_known_action(positional[1])) {
        return Command{Target::excubitor(), positional[1]};
    }
    return std::nullopt;
}

bool should_ensure_supervisor(const Command& command) {
    if (command.action == "status") return false;
    if (command.target.kind == Target::Kind::excubitor && command.action == "stop") return false;
    return true;
}

std::string usage() {
    return "Usage:\n"
           "  excubitorctl service <code> <start|stop|restart|status|kill-port|claude-port-fix> [--port=<n>] [--json]\n"
           "  excubitorctl excubitor <start|stop|restart|status> [--json]";
}

Json client_error(const std::string& message) {
    Json error = Json::object();
    error["code"] = "CLIENT_ERROR";
    error["message"] = message;
    Json body = Json::object();
    body["ok"] = false;
    body["error"] = std::move(error);
    return body;
}

} // namespace

CtlDependencies default_ctl_dependencies() {
    CtlDependencies dependencies;
    dependencies.request = [](const RequestInput& input) { return request_local_control(input); };
    dependencies.ensure_supervisor = [] { ensure_local_control_supervisor(); };
    return dependencies;
}

CtlResult run_excubitorctl(const std::vector<std::string>& argv, const CtlDependencies& dependencies) {
    CtlResult result;
    const bool json = std::find(argv.begin(), argv.end(), "--json") != argv.end();
    const auto port_argument = std::find_if(argv.begin(), argv.end(), [](const std::string& argument) {
        return lapilli::text::starts_with(argument, "--port=");
    });
    std::optional<double> port;
    if (port_argument != argv.end()) {
        port = lapilli::js_math::js_to_number(std::string_view(*port_argument).substr(7));
        if (!lapilli::js_math::js_is_integer(*port) || *port < 1 || *port > 65535) {
            result.err = "excubitorctl: --port must be an integer from 1 to 65535\n";
            result.exit_code = 2;
            return result;
        }
    }
    std::vector<std::string> positional;
    for (const std::string& argument : argv) {
        if (argument == "--json") continue;
        if (port_argument != argv.end() && argument == *port_argument) continue;
        positional.push_back(argument);
    }
    const std::optional<Command> command = parse_command(positional);
    if (!command) {
        result.err = usage() + "\n";
        result.exit_code = 2;
        return result;
    }

    try {
        if (should_ensure_supervisor(*command)) dependencies.ensure_supervisor();
        RequestInput input;
        input.target = command->target;
        input.action = command->action;
        input.actor = "excubitorctl";
        input.port = port;
        Json response = dependencies.request(input);
        if (json && response.at("ok")==false && response.contains("payload") &&
            response.at("payload").value("kind","")=="control-result") {
            const auto stage=startup::stage(response.at("payload").at("value").value("command",""));
            if (!stage.empty()) response["startup_stage"]=stage;
        }
        result.out = (json ? lapilli::json::stringify(response) : render_response(response)) + "\n";
        result.exit_code = response.at("ok").get<bool>() ? 0 : 1;
    } catch (const std::exception& error) {
        if (json) result.out = lapilli::json::stringify(client_error(error.what())) + "\n";
        else result.err = std::string("excubitorctl: ") + error.what() + "\n";
        result.exit_code = 1;
    }
    return result;
}

} // namespace excubitor::local_control
