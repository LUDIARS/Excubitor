// Domain: secret-launcher
// Starts a program that needs secrets without putting them on its command line, in its environment or in a log
// (src/secret-launcher/launch.ts, SPEC-EX-SECRET-LAUNCHER):
//   1. secret files left by a launch that was killed are removed,
//   2. each secret goes into a file in a folder only this OS user may enter,
//   3. the program starts with the files' paths, never the values, and without the variables that held them,
//   4. the files are deleted once it is ready (start_service) or has ended (run_once), and when anything fails.
//      A file that cannot be deleted is an error.
// What the program prints goes through a redactor.
#pragma once

#include "common/env.hpp"
#include "process/piped_child.hpp"

#include <chrono>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace excubitor::secret_launcher {

using lapilli::process::EnvList;

/** `key` names the file in `args` and `extra_env`. */
struct SecretFile {
    std::string key;
    std::string extension;
    std::function<std::string(const std::map<std::string, std::string>& secrets)> render;
};
/** key -> path */
using SecretPaths = std::map<std::string, std::string>;

struct LaunchOptions {
    /** Lowercase; also the folder under the secret directory's root. */
    std::string name;
    /** name -> value. A blank one is an error that names it. */
    std::vector<std::pair<std::string, std::string>> secrets;
    std::vector<SecretFile> files;
    std::string command;
    std::function<std::vector<std::string>(const SecretPaths& paths)> args;
    /** Not secret: what points at a file (PGPASSFILE). */
    std::function<EnvList(const SecretPaths& paths)> extra_env;
    /** All the program gets besides `extra_env`; the secrets' names are taken out. */
    EnvList env;
    std::optional<std::string> cwd;
    /** Unset: default_secret_dir(name). */
    std::optional<std::string> secret_dir;
    /** The program's own words (redacted) and this launcher's lines. */
    std::function<void(std::string_view text)> out;
    std::function<void(std::string_view text)> err;
};

struct OnceOptions {
    /** The program's input (PipedChildOptions::input). */
    std::function<std::string()> input;
    /** Its output as it is, for a program that writes data (pg_dump). When this throws the program is ended. */
    std::function<void(std::string_view bytes)> raw_output;
};
/** Runs the program to its end. Throws std::runtime_error when it could not start or a file could not be deleted. */
process::ChildExit run_once(const LaunchOptions& options, const OnceOptions& once = {});

/** A program that goes on running. */
class Service {
public:
    virtual ~Service() = default;
    virtual void stop() = 0;
    /** Its end, once it has come; waits at most `limit`. */
    virtual std::optional<process::ChildExit> wait(std::chrono::milliseconds limit) = 0;
};

struct ServiceOptions {
    /** Asked again and again until it says true. */
    std::function<bool()> ready;
    std::chrono::milliseconds ready_timeout{60'000};
    std::chrono::milliseconds ask_every{200};
};
/** Throws when the program does not get ready, ends before that, or a file could not be deleted; it is ended then. */
std::unique_ptr<Service> start_service(const LaunchOptions& options, const ServiceOptions& service);

/** tcpReady: 127.0.0.1:<port> takes a connection. Throws for a port that is none. */
std::function<bool()> tcp_ready(int port);

/** "(code 1)" and the like, for a message. */
std::string describe_exit(const process::ChildExit& exit);

} // namespace excubitor::secret_launcher
