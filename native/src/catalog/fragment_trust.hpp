// Domain: catalog
// The repository trust policy for service-owned catalogs (src/catalog/fragment-trust.ts): a
// fragment counts only when its repository is on EXCUBITOR_TRUSTED_FRAGMENT_REPOS (name or path)
// or its `origin` remote is on github.com/LUDIARS. Only the origin URL is read from git config.
#pragma once

#include "common/env.hpp"

#include <optional>
#include <string>

namespace excubitor::catalog {

bool is_trusted_fragment_repository(const env::Reader& env, const std::string& cwd, const std::string& repository_path,
                                    const std::string& repository_name);

/** The `url` of [remote "origin"] in the repository's (common) git config. */
std::optional<std::string> origin_remote_url(const std::string& repository_path);

} // namespace excubitor::catalog
