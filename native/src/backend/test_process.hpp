// Domain: http-api
// Native subprocess helper for isolated C++ tests.
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace excubitor::backend {

struct TestProcessSpec {
    std::string program;
    std::vector<std::string> args;
    std::string cwd;
    /** Set in the child's environment on top of this process's own. */
    std::vector<std::pair<std::string, std::string>> env;
    bool new_process_group=false;
};

class TestProcess {
public:
    TestProcess();
    ~TestProcess();
    TestProcess(const TestProcess&) = delete;
    TestProcess& operator=(const TestProcess&) = delete;

    /** Starts the child; returns its pid. Throws std::runtime_error when it cannot start. */
    long long start(const TestProcessSpec& spec);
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
