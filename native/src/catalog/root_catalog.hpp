// Domain: catalog
// loadCatalog() as a process running in the Excubitor checkout calls it: the fragments under the
// Ars root, the domain root from config.enc, and <root>/excubitor.config.yaml. The supervisor and
// excubitor-backend.exe read the catalog through this.
#pragma once

#include "catalog/loader.hpp"
#include "common/env.hpp"

#include <string>
#include <vector>

namespace excubitor::catalog {

/**
 * Throws CatalogError / YamlError like load_catalog, and what reading config.enc throws.
 * `cache` keeps each fragment's last-known-good copy across calls (one caller at a time).
 */
LoadedCatalog load_root_catalog(const env::Reader& env, const std::string& root_dir, FragmentCache* cache = nullptr);

/** What a read from <root> looks at. */
FragmentContext root_fragment_context(const env::Reader& env, const std::string& root_dir);

/** The files a catalog read depends on: <root>/excubitor.config.yaml, then fragmentFiles(). */
std::vector<std::string> root_catalog_files(const env::Reader& env, const std::string& root_dir);

} // namespace excubitor::catalog
