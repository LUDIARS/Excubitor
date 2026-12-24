// Domain: local-control
#include "supervisor/catalog_runtime.hpp"

#include <utility>

namespace excubitor::supervisor {
namespace {

const Json& services_of(const Json& catalog) {
    static const Json empty = Json::array();
    if (catalog.is_object()) {
        const auto found = catalog.find("services");
        if (found != catalog.end() && found->is_array()) return *found;
    }
    return empty;
}

std::string text_of(const Json& service, const char* key) {
    if (!service.is_object()) return {};
    const auto found = service.find(key);
    return found != service.end() && found->is_string() ? found->get<std::string>() : std::string();
}

} // namespace

CatalogSyncResult sync_catalog(db::Database& database, const Json& catalog, const std::function<std::string()>& new_id) {
    CatalogSyncResult result;
    const auto& services = services_of(catalog);
    // One transaction, and a row is written only when it changed. The reaper refreshes the catalog
    // every 5 seconds: one commit per service (about 90 fsyncs back to back) kept the write lock busy
    // for seconds each time, and the backend's writes ran out their busy timeout (database is locked).
    database.exec("BEGIN IMMEDIATE");
    try {
        database.run(
            "DELETE FROM service_instances WHERE service_id IS NULL OR service_id IN (SELECT id FROM services WHERE id IS NULL)");
        database.run("DELETE FROM services WHERE id IS NULL");
        for (const auto& service : services) {
            database.run(
                "INSERT INTO services (id, code, name, catalog_snapshot, is_active, created_at, updated_at) "
                "VALUES (?, ?, ?, ?, 1, unixepoch() * 1000, unixepoch() * 1000) "
                "ON CONFLICT (code) DO UPDATE SET name = EXCLUDED.name, catalog_snapshot = EXCLUDED.catalog_snapshot, "
                "is_active = 1, updated_at = unixepoch() * 1000 "
                "WHERE services.name IS NOT EXCLUDED.name OR services.catalog_snapshot IS NOT EXCLUDED.catalog_snapshot "
                "OR services.is_active IS NOT 1",
                {new_id(), text_of(service, "code"), text_of(service, "name"), lapilli::json::stringify(service)});
            ++result.upserted;
        }
        if (!services.empty()) {
            std::string placeholders;
            std::vector<db::Value> params;
            for (const auto& service : services) {
                placeholders += placeholders.empty() ? "?" : ", ?";
                params.emplace_back(text_of(service, "code"));
            }
            result.deactivated = static_cast<int>(database
                                                      .all("UPDATE services SET is_active = 0, updated_at = unixepoch() * 1000 "
                                                           "WHERE is_active = 1 AND code NOT IN (" + placeholders + ") RETURNING id",
                                                           params)
                                                      .size());
        }
        database.exec("COMMIT");
    } catch (...) {
        try {
            database.exec("ROLLBACK");
        } catch (...) {
        }
        throw;
    }
    return result;
}

CatalogRuntime::CatalogRuntime(CatalogRuntimeDeps deps) : deps_(std::move(deps)) {}

Json CatalogRuntime::refresh() {
    std::lock_guard<std::mutex> serial(refresh_mutex_);
    Json catalog = deps_.load();
    if (deps_.sync) deps_.sync(catalog);
    if (deps_.publish) deps_.publish(catalog);
    std::map<std::string, Json> services;
    for (const auto& service : services_of(catalog)) services[text_of(service, "code")] = service;  // later wins
    {
        std::lock_guard<std::mutex> lock(services_mutex_);
        services_ = std::move(services);
    }
    return catalog;
}

std::optional<Json> CatalogRuntime::service(const std::string& code) const {
    std::lock_guard<std::mutex> lock(services_mutex_);
    const auto found = services_.find(code);
    if (found == services_.end()) return std::nullopt;
    return found->second;
}

Json initialize_catalog(CatalogRuntime& runtime, const CatalogStartup& startup, const std::function<bool()>& should_stop,
                        bool skip_autostart) {
    const auto stop = [&] { return should_stop && should_stop(); };
    Json catalog = runtime.refresh();
    if (stop()) return catalog;
    if (startup.reconcile) startup.reconcile(catalog);
    if ((startup.safe_mode && startup.safe_mode()) || skip_autostart || stop()) return catalog;
    if (startup.autostart) startup.autostart(catalog, should_stop);
    if (stop()) return catalog;
    if (startup.auto_launch) startup.auto_launch(catalog, should_stop);
    return catalog;
}

} // namespace excubitor::supervisor
