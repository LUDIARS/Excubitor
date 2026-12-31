// Domain: service-startup
// How a service is started (manager.ts spawnReservedService, before the spawn itself):
//   - start_script wins for node / python / dev-process-md (an existing start-<service>.bat)
//   - app: exec + exec_args
//   - node / python: the first word of `command`, from cwd
//   - dev-process-md: the first command of the first bash/sh block of <cwd>/dev-process.md
// plus the hot-reload guard (hot-reload.ts) and the default cwd.
#pragma once

#include <lapilli/json.hpp>

#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace excubitor::process {

class LaunchError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

struct HotReloadSource {
    enum class Kind { command, dev_process_md, start_script };
    Kind kind = Kind::command;
    /** The command text, or the start_script path. */
    std::string text;
};

struct LaunchPlan {
    std::string command;
    std::vector<std::string> args;
    std::optional<std::string> cwd;
    HotReloadSource hot_reload;
};

/** splitCommand: whitespace-separated words, "double quoted" parts kept together (no escapes). */
std::vector<std::string> split_command(const std::string& input);

/** resolveDevProcessCommand(cwd). Throws LaunchError (the file's absence included). */
std::string resolve_dev_process_command(const std::string& cwd);
/** The same on the file's text (for tests). */
std::string dev_process_command_from_text(const std::string& text, const std::string& cwd);

/** detectHotReloadCommand: the marker of the first watch / dev-server pattern, or nullopt. */
std::optional<std::string> detect_hot_reload_command(const std::string& input);

/** assertHotReloadAllowed. Throws LaunchError with Node's message. */
void assert_hot_reload_allowed(const lapilli::Json& service, const HotReloadSource& source, bool allow_hot_reload = false);

/** The command, arguments, cwd and hot-reload source. Throws LaunchError with Node's messages. */
LaunchPlan plan_launch(const lapilli::Json& service);

} // namespace excubitor::process
