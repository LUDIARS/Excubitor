// Domain: startup-preflight
// What differs per platform in the checks: how a program is named and found, who may write a folder,
// and what only the Linux start does. Reads file metadata only.
// @spec spec/feature/startup-preflight.md
#pragma once

#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace excubitor::preflight::platform {

/** What a program's name may be completed with, the name as written first. */
std::span<const std::string_view> program_endings() noexcept;
/** Between the folders of PATH. */
char path_separator() noexcept;
/** A regular file this user may run. */
bool is_program(const std::string& path);
/** Whether this user may create files in the folder. */
bool is_writable_folder(const std::string& path);
/** Why the start would refuse this key file; nullopt when nothing is wrong or there is none. */
std::optional<std::string> key_file_problem(const std::string& path);
/** The supervisor makes missing keys on its first start (supervisor/local_keys.hpp). */
bool creates_missing_keys() noexcept;
/** The start asks the source peer for bound values (supervisor/vault_peer.cpp). */
bool asks_source_peer() noexcept;

} // namespace excubitor::preflight::platform
