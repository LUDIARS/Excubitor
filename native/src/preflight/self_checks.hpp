// Domain: startup-preflight
// Whether Excubitor itself could be started again, checked while the running one keeps running: its
// catalog, executables, port, data, keys and stores. Nothing is created, locked, migrated or opened
// for writing.
// @spec spec/feature/startup-preflight.md
#pragma once

#include "catalog/loader.hpp"
#include "common/env.hpp"
#include "preflight/port_checks.hpp"
#include "preflight/report.hpp"
#include "secrets/config_store.hpp"
#include "secrets/master_key.hpp"
#include "vault/vault.hpp"

#include <optional>
#include <string>

namespace excubitor::preflight {

/** One reading of the catalog; `error` says why there is none. */
struct CatalogReading {
    std::optional<catalog::LoadedCatalog> loaded;
    std::string error;
};

struct SelfSources {
    const env::Reader& env;
    /** The Excubitor checkout. */
    const std::string& root_dir;
    /** The folder of the running executable, where its siblings are installed. */
    const std::string& program_dir;
    const CatalogReading& catalog;
    secrets::MasterKeys& keys;
    secrets::ConfigStore& config;
    const vault::Vault& vault;
    const PortView& ports;
};

/** self.* and Excubitor's own port.in_use. */
void check_self(const SelfSources& sources, Checks& out);

} // namespace excubitor::preflight
