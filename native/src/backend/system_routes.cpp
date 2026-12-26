// Domain: http-api
#include "backend/system_routes.hpp"

#include "process/topology.hpp"

namespace excubitor::backend {

using lapilli::Json;

void VersionState::set_runtime(const std::string& version) {
    std::lock_guard lock(mutex_);
    runtime_ = version;
}

void VersionState::set_build(Json build) {
    std::lock_guard lock(mutex_);
    build_ = std::move(build);
}

Json VersionState::runtime() const {
    std::lock_guard lock(mutex_);
    return runtime_ ? Json(*runtime_) : Json(nullptr);
}

Json VersionState::build() const {
    std::lock_guard lock(mutex_);
    return build_;
}

void add_system_routes(ApiRouter& router, const BootMode& mode, const VersionState& versions, const CatalogState& catalog,
                       const env::Reader& env) {
    router.add("GET", "/api/v1/system", [mode, &versions](const ApiRequest&) {
        Json body = Json::object();
        body["service"] = "excubitor";
        body["safe_mode"] = mode.safe;
        body["log_safe_mode"] = mode.log_safe;
        body["service_mode"] = mode.service;
        body["runtime_version"] = versions.runtime();
        body["build_version"] = versions.build();
        return json_response(body);
    });
    router.add("GET", "/api/v1/topology", [&catalog, &env](const ApiRequest&) {
        std::vector<std::string> warnings;  // reported when the catalog was read
        Json body = Json::object();
        body["env"] = process::topology_from_catalog(*catalog.get(), env, warnings);
        return json_response(body);
    });
}

} // namespace excubitor::backend
