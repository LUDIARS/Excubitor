// Domain: secret-launcher
// A folder for temporary secret files that only this OS user may enter (src/secret-launcher/private-dir.ts). Its access list is
// set again and checked at every launch.
#pragma once

#include "common/env.hpp"

#include <string>
#include <vector>

namespace excubitor::secret_launcher {

/** Throws unless it is lowercase letters, digits and '-' (max 63); it becomes part of a folder name. */
void assert_launch_name(const std::string& name);

/** %LOCALAPPDATA%\LUDIARS\secret-launch\<name>; elsewhere under XDG_RUNTIME_DIR or ~/.local/state. */
std::string default_secret_dir(const std::string& name, const env::Reader& env);

/** Makes the folder when it is missing and limits it to this user. Throws when it is not private afterwards. */
void ensure_private_dir(const std::string& dir);

/** %LOCALAPPDATA%, else <home>\AppData\Local */
std::string local_app_data(const env::Reader& env);

/** The SID of the user this process runs as (Windows). Throws. */
std::string current_user_sid();

/** <SystemRoot>\System32\<tool>: a program of the same name earlier on PATH is never picked up. */
std::string system32(const std::string& tool);
/** Runs a System32 tool; its stdout. Throws when it fails. */
std::string run_system_tool(const std::string& tool, const std::vector<std::string>& arguments);

} // namespace excubitor::secret_launcher
