// Domain: http-api
// Stage 4a: the Node backend (dist/server.js) as a child of excubitor-backend.exe, until every route
// has moved to C++ (stage 7 removes it). The child inherits this process's stdout / stderr (the
// supervisor points them at data/process-logs/excubitor.{out,err}.log) and dies with this process:
// on Windows it runs in a Job Object that kills it when the last handle closes, on Linux it gets
// SIGKILL when the parent dies.
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace excubitor::backend {

struct NodeChildSpec {
    std::string program;
    std::vector<std::string> args;
    std::string cwd;
    /** Set in the child's environment on top of this process's own. */
    std::vector<std::pair<std::string, std::string>> env;
};

class NodeChild {
public:
    NodeChild();
    ~NodeChild();
    NodeChild(const NodeChild&) = delete;
    NodeChild& operator=(const NodeChild&) = delete;

    /** Starts the child; returns its pid. Throws std::runtime_error when it cannot start. */
    long long start(const NodeChildSpec& spec);
    /** Blocks until the child exits; its exit code (128 + signal on POSIX). */
    int wait();
    /** Ends the child (and, on Windows, everything it started inside the job). */
    void terminate();
    [[nodiscard]] long long pid() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

/** A loopback port free at the moment of the call (bind to 0, read it, close). */
std::uint16_t pick_free_loopback_port();

} // namespace excubitor::backend
