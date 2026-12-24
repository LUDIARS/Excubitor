// Domain: release
// The texts of a distribution (src/release/launcher.ts):
//   start.bat / start.sh       put bin/ on PATH and start the primary program in app/
//   bin/<name>.cmd / <name>    call a cli component of packages/<code>
//   README.txt
#pragma once

#include <string>
#include <vector>

namespace excubitor::release {

struct CliBin {
    /** The command's name on PATH. */
    std::string name;
    /** packages/<code> */
    std::string subdir;
    /** The script in it. */
    std::string entry;
};
struct LauncherOptions {
    std::string name;
    std::string display_name;
    std::string version;
    std::string start_cmd;
    std::vector<std::string> start_args;
    std::vector<CliBin> cli_bins;
    /** runtime/node goes with it; else the machine's is used. */
    bool bundled_node = false;
    std::vector<std::string> readme_notes;
};

std::string start_bat(const LauncherOptions& options);
std::string start_sh(const LauncherOptions& options);
std::string shim_bat(const CliBin& bin, bool bundled_node);
std::string shim_sh(const CliBin& bin, bool bundled_node);
std::string readme(const LauncherOptions& options);

} // namespace excubitor::release
