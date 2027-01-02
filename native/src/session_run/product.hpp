// Domain: session-run
// The one product of an attempt: started without a shell, watched, and ended with everything it started.
// What is left is counted, never assumed: Linux makes this process the parent of every orphan below it, Windows holds them all in a job.
#pragma once

#include <lapilli/process.hpp>

#include <chrono>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace excubitor::session_run {

struct ProductStart {
    std::string executable;
    std::vector<std::string> args;
    std::string cwd;
    lapilli::process::EnvList env;
    /** Empty: the output is thrown away. */
    std::string log_file;
};

struct ProductExit {
    /** Unset when a signal ended it. */
    std::optional<long long> code;
};

class Product {
public:
    virtual ~Product() = default;
    [[nodiscard]] virtual long long pid() const = 0;
    /** Its end, once it has come. What it started may still run. */
    virtual std::optional<ProductExit> poll() = 0;
    /** Asks it and what shares its process group to end. Windows has no such request for a windowless process: nothing happens. */
    virtual void ask_to_stop() = 0;
    /** Ends all that is left and counts what would not go. Unset: it could not be looked up. */
    virtual std::optional<long long> end_all(std::chrono::milliseconds within) = 0;
};

/** This system lets the runner find every process below it. */
bool can_count_processes() noexcept;

/**
 * Throws std::runtime_error. Call it on the main thread and only once in a process: on Linux the product ends with the thread
 * that started it, and every child of this process is taken for the product's.
 */
std::unique_ptr<Product> start_product(const ProductStart& start);

} // namespace excubitor::session_run
