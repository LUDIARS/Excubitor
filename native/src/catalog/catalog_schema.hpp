// Domain: catalog
// ServiceSchema and CatalogSchema of src/catalog/loader.ts (and AndroidAppSchema of
// src/android/config.ts), field for field and in the same order: the order is the output order.
// When a field changes on the Node side, change it here in the same PR.
#pragma once

#include "catalog/zod.hpp"

namespace excubitor::catalog {

const zod::Schema& service_schema();
/** CatalogSchema with `services` taken as already-parsed services. */
const zod::Schema& catalog_schema();

} // namespace excubitor::catalog
