// Domain: http-api
#include "backend/catalog_state.hpp"

namespace excubitor::backend {

using lapilli::Json;

CatalogPtr CatalogState::get() const {
    std::lock_guard lock(mutex_);
    return current_;
}

void CatalogState::set(Json catalog) {
    auto next = std::make_shared<const Json>(std::move(catalog));
    {
        std::lock_guard lock(mutex_);
        current_ = next;
    }
    for (const auto& listener : listeners_) listener(next);
}

void CatalogState::on_change(std::function<void(const CatalogPtr&)> listener) { listeners_.push_back(std::move(listener)); }

const Json* find_service(const Json& catalog, const std::string& code) {
    const auto services = catalog.find("services");
    if (services == catalog.end() || !services->is_array()) return nullptr;
    for (const auto& service : *services) {
        if (service_text(service, "code") == code) return &service;
    }
    return nullptr;
}

std::string service_text(const Json& service, const char* key) {
    const auto found = service.find(key);
    return found != service.end() && found->is_string() ? found->get<std::string>() : std::string();
}

} // namespace excubitor::backend
