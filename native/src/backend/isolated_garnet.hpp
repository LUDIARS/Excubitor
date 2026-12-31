// Domain: http-api
#pragma once
#include "backend/isolated_clusters.hpp"

namespace excubitor::backend {
// Separate endpoint grant. Both callbacks are confined to one fixture root.
// No path is supplied by HTTP, the catalog or the marker.
struct GarnetInventory {
    ClusterInventory data;
    std::function<std::optional<std::string>(const std::string&)> marker;
    std::function<bool(const std::string&)> regular;
};
using CurrentGarnet=std::function<std::shared_ptr<const GarnetInventory>()>;

inline std::optional<Json> garnet_status(const GarnetInventory& view) {
    if (!view.marker || !view.regular) return {};
    const auto ports=inventory_ports(view.data,{{"garnet-app",nullptr}});
    if (!ports) return {};
    auto entries=inventory_flags(view.data,{"GARNET_APP_ACL_HASHES","GARNET_APP_CONCORDIA_PASSWORD",
        "CONCORDIA_KVS_URL","GARNET_APP_REVISOR_PASSWORD","REVISOR_KVS_URL"});
    if (!entries) return {};
    // src/garnet-app/{release,install}.ts: installation metadata only.
    const auto matches=[&](const std::string& dir,const char* version,const char* digest,
                           std::initializer_list<const char*> required){
        const auto bytes=view.marker(dir+".garnet-app-install.json");
        if (!bytes) return false;
        const auto stamp=Json::parse(*bytes,nullptr,false);
        if (!stamp.is_object() || !stamp.contains("version") || stamp.at("version")!=version ||
            !stamp.contains("sha256") || stamp.at("sha256")!=digest) return false;
        for (auto file:required) if (!view.regular(dir+file)) return false;
        return true;
    };
    const bool installed=matches("bin/dotnet-runtime-10.0.15/","10.0.15",
        "c9f219ad2ec570478f4b1950ae56f88a48e76cabba75e7f54764a1d8a9009e87",
        {"dotnet.exe","host/fxr/10.0.15/hostfxr.dll","shared/Microsoft.NETCore.App/10.0.15/coreclr.dll"})
        && matches("bin/garnet-2.2.14/","2.2.14",
        "8d7a99ab34fce4ecdb6c63b54db03407fd442ac083514c752fe98328897e384a",{"net10.0/GarnetServer.exe"});
    return Json{{"installed",installed},{"port",ports->at("garnet-app")},{"entries",std::move(*entries)}};
}

inline RelayOptions isolated_garnet(CurrentGarnet current) {
    return isolated_inventory("/api/v1/garnet-app",std::move(current),garnet_status);
}
} // namespace excubitor::backend
