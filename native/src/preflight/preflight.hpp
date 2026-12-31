// Domain: startup-preflight
// One startup preflight: chooses the targets, reads the catalog, the listeners and the encrypted
// configuration once, runs every check and never stops at the first gap. Changes nothing.
// @spec spec/feature/startup-preflight.md
#pragma once

#include "common/env.hpp"
#include "preflight/origin_checks.hpp"
#include "preflight/port_checks.hpp"
#include "preflight/report.hpp"

#include <cstddef>
#include <functional>
#include <string>
#include <vector>

namespace excubitor::preflight {

/** The code that names Excubitor itself. */
inline constexpr const char* kSelf = "excubitor";
inline constexpr std::size_t kMaxCodes = 64;
inline constexpr std::size_t kMaxCodeLength = 128;

struct Request {
    /** Empty: Excubitor itself and every enabled service it can start. */
    std::vector<std::string> codes;
    /** Also read the live public routes. */
    bool external = false;
};

/** Whose state is checked; tests substitute the readers. */
struct Context {
    const env::Reader& env;
    /** The Excubitor checkout, absolute. */
    std::string root_dir;
    /** The folder of the running executable. */
    std::string program_dir;
    /** "caller" or "backend". */
    std::string environment;
    std::function<PortView()> ports;
    std::function<lapilli::http::ClientResponse(const lapilli::http::ClientRequest&)> fetch;
};

/** This process: its environment, its executable, the machine's listeners and the network. */
Context process_context(std::string root_dir, std::string environment);

/** Whether `code` may name a target: 1 to kMaxCodeLength bytes, no control characters. */
bool is_valid_code(std::string_view code) noexcept;

/** Every gap of every target, dependencies before their dependents. */
Report run(const Request& request, const Context& context);

} // namespace excubitor::preflight
