// Domain: catalog
// updateServiceCatalogInfo (src/catalog/editor.ts): changes four fields of one service in the catalog
// file of the repository that owns it, line by line, so comments and everything else stay as they are.
#pragma once

#include "catalog/fragments.hpp"

#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace excubitor::catalog {

/** Field and new value (nullopt removes the line), in the order project_code, subdomain, frontend_url, domain. */
using CatalogPatch = std::vector<std::pair<std::string, std::optional<std::string>>>;

/** ownedCatalogPath: the one trusted fragment that has this code. Throws std::runtime_error. */
std::string owned_catalog_path(const std::string& code, const FragmentContext& context);

/** The text with the patch applied. Throws when the service has no block of its own ("  - code: x"). */
std::string edit_catalog_text(const std::string& text, const std::string& code, const CatalogPatch& patch);

/** Edits the owning file. Returns what was written: {"project_code": ..., ...}. */
Json update_service_catalog_info(const std::string& code, const CatalogPatch& patch, const FragmentContext& context);

} // namespace excubitor::catalog
