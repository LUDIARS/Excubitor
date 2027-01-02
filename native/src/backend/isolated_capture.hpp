// Domain: http-api
#pragma once
#ifdef EXCUBITOR_ISOLATED_PORT_READS
#include "backend/service_list.hpp"
#include <net/if.h>
#include <ifaddrs.h>
#include <chrono>

namespace excubitor::backend {
// Additional tripwire for the lab build. Namespace creation belongs to the launcher.
inline bool loopback_only() {
    ifaddrs* entries = nullptr;
    if (getifaddrs(&entries) != 0 || !entries) return false;
    bool ok = true;
    for (auto* item = entries; item; item = item->ifa_next)
        if (!(item->ifa_flags & IFF_LOOPBACK)) ok = false;
    freeifaddrs(entries);
    return ok;
}

inline process::PortCapture isolated_capture(const std::string& db_path, const lapilli::Json& declarations,
                                             int port, std::int64_t captured, std::string hostname) {
    excubitor::process::PortCapture batch;
    batch.captured_ms = captured;
    if (!declarations.is_array() || !loopback_only()) return batch;
    batch.listeners = excubitor::process::checked_linux_listeners(port);
    if (!batch.listeners) return batch;
    batch.services = declarations;
    const auto epoch = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    return service_capture(db_path, epoch, std::move(hostname), std::move(batch));
}
} // namespace excubitor::backend
#endif
