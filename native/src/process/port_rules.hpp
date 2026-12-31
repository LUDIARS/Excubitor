// Domain: service-startup
// The rules that decide which listener may stand for a service (pure):
//   - container_forwarder.ts  container port forwarders (OrbStack, Docker Desktop, ...) are never a service
//   - tailscale-serve.ts       tailscaled's forwarding listeners on Tailscale addresses, for services
//                              that set `tailscale_serve: true`, are not occupation
//   - catalog/ports.ts         the ports a service declares (port, frontend/backend, ports[])
//   - catalog/runtime-kind.ts  the runtimes Excubitor spawns itself
// Services are the catalog JSON (CatalogSchema's output) as catalog::load_catalog returns it.
#pragma once

#include "process/describe.hpp"
#include "process/listeners.hpp"

#include <lapilli/json.hpp>

#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace excubitor::process {

using Json = lapilli::Json;

/** isContainerPortForwarder: false for a missing description. */
bool is_container_port_forwarder(const std::optional<ProcessDescription>& process);

/** isTailscaleAddress: 100.64.0.0/10 or fd7a:115c:a1e0::/48 (brackets and %zone ignored). */
bool is_tailscale_address(std::string_view address);
/** isTailscaleServeBinding: tailscaled listening on a Tailscale address. */
bool is_tailscale_serve_binding(const PortBinding& binding);
/** usesTailscaleServe: the service (or its JSON text, as in catalog_snapshot) has `tailscale_serve: true`. */
bool uses_tailscale_serve(const Json& service);
/** listenersForService: drop the serve bindings for services that use the exception. */
std::vector<PortListener> listeners_for_service(const Json& service, const std::vector<PortListener>& listeners);

struct ManagedPort {
    std::string role;
    long long port = 0;
    std::optional<std::string> env;
};
/** managedPortsForService: component/service, frontend, backend, then ports[]; first role per port wins. */
std::vector<ManagedPort> managed_ports_for_service(const Json& service);

/** isLocalProcessRuntime: node, python, dev-process-md, app. */
bool is_local_process_runtime(std::string_view runtime);

// Only the owner of an observation may supply this. Missing/failed collection
// is nullopt, never an empty set of listeners. No OS enumeration here.
struct ListenerSample {
    std::vector<RawListener> rows;
    std::map<long long, std::string> names;
};

class PortSnapshot {
public:
    // Takes normalized catalog entries and the active stateByCode at capture.
    static std::optional<PortSnapshot> build(const Json& services,
        const std::map<std::string, std::string>& states, const std::optional<ListenerSample>& sample);
    const std::optional<Json>& service_list() const { return service_list_; }
    const Json& report() const { return report_; }

    // The caller supplies an authorized joined row. Returns only the port and
    // ownership fields of serviceRowView, never the raw catalog or health detail.
    Json service_fields(const Json& row, const std::string& local_hostname) const;
private:
    friend class PortReportCache;
    std::optional<Json> service_list_;
    PortSnapshot() = default;
    std::map<int, PortListener> by_port_;
    Json report_;
};

} // namespace excubitor::process
