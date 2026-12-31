// Domain: catalog
// loadCatalog() (src/catalog/loader.ts) and readRuntimeConfig() (runtime-config.ts):
//   - each fragment service is validated on its own; invalid and untrusted ones are dropped
//   - a code claimed by two fragments is dropped entirely (fail closed)
//   - excubitor.config.yaml supplies everything but `services` and must not contain it
// The result is CatalogSchema's output: the same JSON the Node version builds.
#pragma once

#include "catalog/fragments.hpp"

#include <stdexcept>
#include <string>
#include <vector>

namespace excubitor::catalog {

class CatalogError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

struct LoadedCatalog {
    Json catalog;
    /** What the Node version logs as warnings (fragment issues, ignored services). */
    std::vector<std::string> warnings;
};

/** readRuntimeConfig(path): the YAML object (interpolated). Throws CatalogError / YamlError. */
Json read_runtime_config(const FragmentContext& context, const std::string& path);

/** loadCatalog(runtimeConfigPath). Throws CatalogError when the runtime config or the catalog is invalid. */
LoadedCatalog load_catalog(const FragmentContext& context, const std::string& runtime_config_path);

} // namespace excubitor::catalog
