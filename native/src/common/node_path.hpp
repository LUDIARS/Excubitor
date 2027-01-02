// Domain: shared-primitives
// The parts of Node's `path` module the ported code uses, with Node's results (path.win32 on
// Windows, path.posix elsewhere), plus the "forward slashes, no trailing slash" spelling the
// catalog and roots use.
#pragma once

#include <string>
#include <string_view>

namespace excubitor::node_path {

/** path.resolve(base, relative): absolute, normalized, native separators, no trailing separator. */
std::string resolve(std::string_view base, std::string_view relative = {});
/** path.join(a, b) for an absolute `a` (normalized, native separators). */
std::string join(std::string_view a, std::string_view b);
/** path.dirname(p) (keeps the separators p has). */
std::string dirname(std::string_view p);
std::string win32_dirname(std::string_view p);
std::string posix_dirname(std::string_view p);
/** path.isAbsolute(p). */
bool is_absolute(std::string_view p);
/** p with '\' turned into '/' and trailing '/' removed (roots.ts normalizeRoot). */
std::string forward_slashes(std::string_view p);

} // namespace excubitor::node_path
