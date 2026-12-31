// Domain: catalog
// arsRoot() (src/shared/roots.ts) and interpolateRoots() (src/catalog/interpolate.ts).
#pragma once

#include "common/env.hpp"

#include <string>
#include <string_view>

namespace excubitor::catalog {

/** EXCUBITOR_ARS_ROOT ?? LUDIARS_ROOT (trimmed), else the parent of `cwd`; '/' separators, no trailing '/'. */
std::string ars_root(const env::Reader& env, const std::string& cwd);

/** Replaces every ${ARS_ROOT} and ${DOMAIN_ROOT} in the text. */
std::string interpolate_roots(std::string_view text, const std::string& ars_root, const std::string& domain_root);

} // namespace excubitor::catalog
