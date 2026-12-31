// Domain: service-startup
// executable-resolver.ts (design.md §17.4.2): resolve the first word of a service command to an
// executable, deciding whether cmd.exe has to sit in between. Only .cmd / .bat entries need it;
// npm / npx shims are replaced by node.exe + the bundled CLI so the returned pid is the real
// service. Outside Windows there is no cmd.exe question: the command runs as it is.
#pragma once

#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace excubitor::process {

struct ResolvedCommand {
    /** An absolute path when started directly; the original token when it goes through cmd.exe. */
    std::string command;
    bool shell = false;
    /** Arguments to put before the service's own (the npm CLI script when a shim is replaced). */
    std::vector<std::string> prefix_args;
};

struct ResolveOptions {
    std::string cwd;
    /** Case-insensitive lookup in the child's environment (PATH, PATHEXT, APPDATA). */
    std::function<std::optional<std::string>(const std::string&)> env;
    bool windows =
#ifdef _WIN32
        true;
#else
        false;
#endif
    /** statSync(p).isFile() (injected for tests). */
    std::function<bool(const std::string&)> is_file;
};

ResolvedCommand resolve_executable(const std::string& command, const ResolveOptions& options);

} // namespace excubitor::process
