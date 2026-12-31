// Domain: startup-preflight
// What the startup preflight found, and its stable shapes: the JSON "excubitor.preflight/1", the exit
// code and the text for people. Names, paths and states only; no check may put a secret value here.
// @spec spec/interface/preflight.md
#pragma once

#include <lapilli/json.hpp>

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace excubitor::preflight {

using Json = lapilli::Json;

inline constexpr std::string_view kSchema = "excubitor.preflight/1";

enum class Status : std::uint8_t { ok, warn, unknown, fail };
enum class Result : std::uint8_t { pass, unknown, fail };

std::string_view to_string(Status status) noexcept;
std::string_view to_string(Result result) noexcept;

struct Check {
    /** The machine name of the check ("env.required"). */
    std::string id;
    Status status = Status::ok;
    /** What it is about: a variable name, a path, "role:port". Empty when there is nothing to name. */
    std::string subject;
    /** For people; not part of the contract. */
    std::string message;
};

using Checks = std::vector<Check>;

/** fail when any check failed, else unknown when any could not be confirmed, else pass. */
Result result_of(const Checks& checks) noexcept;

struct Target {
    enum class Kind : std::uint8_t { excubitor, service };
    Kind kind = Kind::service;
    std::string code;
    std::string runtime;
    /** Asked for; false for a dependency that was added. */
    bool requested = true;
    Checks checks;
};

struct Report {
    std::string checked_at;
    /** "caller" (the CLI's environment) or "backend". */
    std::string environment;
    bool external = false;
    std::vector<Target> targets;
};

/** Over the requested targets; a dependency's gaps count through its dependents' `dependency` check. */
Result result_of(const Report& report) noexcept;

Json to_json(const Report& report);
/** pass 0, fail 1, unknown 3 (2 is a usage error). */
int exit_code(Result result) noexcept;
/** Each target with everything but its `ok` checks. */
std::string render(const Report& report);

} // namespace excubitor::preflight
