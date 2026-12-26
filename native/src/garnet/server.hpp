// Domain: garnet-app
// Garnet, started for the two KVSs of this PC (src/garnet-app/server.ts, server-args.ts, orphans.ts, paths.ts, SPEC-EX-GARNET-APP):
// from this machine only, with an access list, in memory only.
#pragma once

#include "common/env.hpp"
#include "garnet/users.hpp"
#include "secret_launcher/launch.hpp"

#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace excubitor::garnet {

struct Paths {
    /** %LOCALAPPDATA%\LUDIARS\<code>, or its variable. */
    std::string root;
    /** The pinned program and runtime, those of garnet-app for both. */
    std::string garnet_dir;
    std::string executable;
    std::string runtime_dir;
    /** Garnet's folder. It stays empty: a file in it means that something was written to disk. */
    std::string work_dir;
};
Paths paths(const Instance& instance, const env::Reader& env);
bool is_installed(const Paths& paths);

/** What GarnetServer is started with. Paths only, never a password or hash. Throws for a port that is none. */
std::vector<std::string> server_args(int port, const std::string& acl_file, const std::string& work_dir);

struct StartOptions {
    int port = 0;
    /** What Excubitor gave the service. */
    const env::Reader* env = &env::process_reader();
    std::function<void(std::string_view text)> out;
    std::function<void(std::string_view text)> err;
    /** Tests. */
    std::optional<std::string> secret_dir = std::nullopt;
};
/**
 * Checks the installation and the empty folder, ends a server that a dead wrapper left on this port, and starts Garnet with the
 * access list in a temporary file that is gone once the port answers. Throws.
 */
std::unique_ptr<secret_launcher::Service> start(const Instance& instance, const StartOptions& options);

struct ProcessInfo {
    long long pid = 0;
    std::string executable;
    std::string command_line;
};
/** The same program with the same --port. */
bool is_orphan(const ProcessInfo& process, const std::string& executable, int port);

} // namespace excubitor::garnet
