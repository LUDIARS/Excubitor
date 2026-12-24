// Domain: logging
// Reading a log file another process is writing: its size now, and a piece of it. On Windows the file is
// opened so that its writer may go on, rename or delete it (a service start rotates its log).
#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace excubitor::log {

/** nullopt when there is no such file. Throws std::runtime_error for anything else. */
std::optional<std::uint64_t> file_size(const std::string& path);

/** At most `length` bytes from `offset`; fewer at the end of the file. Throws std::runtime_error. */
std::string read_range(const std::string& path, std::uint64_t offset, std::size_t length);

/** Every line of the file, without its line end; a last line without one counts too. Throws std::runtime_error. */
void for_each_line(const std::string& path, const std::function<void(std::string_view)>& work);

} // namespace excubitor::log
