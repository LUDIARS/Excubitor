// Domain: http-api
// The catalog the routes and loops of the full backend read (`currentCatalog` of src/index.ts): one immutable
// copy, replaced whole when a changed file was read. Readers keep the copy they took.
#pragma once

#include <lapilli/json.hpp>

#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace excubitor::backend {

using CatalogPtr = std::shared_ptr<const lapilli::Json>;

/** Thread-safety: thread-safe (get() and set()), except on_change(), which comes before the threads start. Reentrancy: listeners run without the lock held and may call get(). */
class CatalogState {
public:
    /** The current catalog; an empty `{"services":[]}` before the first set(). Never null. */
    [[nodiscard]] CatalogPtr get() const;
    /** Replaces the catalog, then calls every listener on this thread. */
    void set(lapilli::Json catalog);
    /** Called after each set() (before the threads start: not synchronized with set()). */
    void on_change(std::function<void(const CatalogPtr&)> listener);

private:
    mutable std::mutex mutex_;
    CatalogPtr current_ = std::make_shared<const lapilli::Json>(lapilli::Json{{"services", lapilli::Json::array()}});
    std::vector<std::function<void(const CatalogPtr&)>> listeners_;
};

/** The service with this code, or null. */
const lapilli::Json* find_service(const lapilli::Json& catalog, const std::string& code);

/** service[key] when it is a non-empty string, else "". */
std::string service_text(const lapilli::Json& service, const char* key);

} // namespace excubitor::backend
