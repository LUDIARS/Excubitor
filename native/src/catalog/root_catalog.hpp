// loadCatalog() as a process running in the Excubitor checkout calls it: the fragments under the
// Ars root, the domain root from config.enc, and <root>/excubitor.config.yaml. The supervisor and
// excubitor-backend.exe read the catalog through this.
#pragma once

#include "catalog/loader.hpp"
#include "common/env.hpp"

#include <string>

namespace excubitor::catalog {

/** Throws CatalogError / YamlError like load_catalog, and what reading config.enc throws. */
LoadedCatalog load_root_catalog(const env::Reader& env, const std::string& root_dir);

} // namespace excubitor::catalog
