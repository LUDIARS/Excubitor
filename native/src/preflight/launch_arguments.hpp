// Domain: startup-preflight
// What a node, python or npm command line would start, read from its arguments alone: a file, a
// script of package.json, or something this check cannot name.
// @spec spec/feature/startup-preflight.md
#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace excubitor::preflight {

struct Entry {
    enum class Kind : std::uint8_t {
        /** Nothing to look for: inline code, a module, a program that is not known here. */
        none,
        /** A file, relative to the working folder. */
        file,
        /** A script of the nearest package.json. */
        script,
        /** A script of another package, which the options choose. */
        other_package,
    };
    Kind kind = Kind::none;
    std::string name;

    bool operator==(const Entry&) const = default;
};

/** `program` is the bare name in lower case, without a folder or a Windows ending. */
Entry launch_entry(std::string_view program, std::span<const std::string> args);

} // namespace excubitor::preflight
