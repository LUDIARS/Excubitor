// Domain: shared-primitives
#pragma once
#include <lapilli/json.hpp>
#include <string_view>

namespace excubitor::local_redis {
inline constexpr const char* code="redis-local";

// Only the service owner can opt in. The port has one source. The launch
// parameters, address and health check are not configurable commands.
inline bool declaration(const lapilli::Json& item) {
#ifndef __linux__
    (void)item;
    return false;
#else
    if (!item.is_object() || !item.contains("code") || item.at("code")!=code ||
        !item.contains("runtime") || item.at("runtime")!="native" ||
        !item.contains("tier") || item.at("tier")!="infra" ||
        !item.contains("port") || !item.at("port").is_number() ||
        item.at("port")<1 || item.at("port")>65535 ||
        !item.contains("cwd") || !item.at("cwd").is_string() ||
        !item.contains("exec") || !item.at("exec").is_string()) return false;
    for (const auto& [key,v]:item.items()) {
        if (key=="code" || key=="name" || key=="tier" || key=="runtime" || key=="cwd" ||
            key=="exec" || key=="port" || key=="disabled") continue;
        if ((key=="autostart" && v==false) || (key=="restart_policy" && v=="no")) continue;
        return false;
    }
    return true;
#endif
}

void check_start(const lapilli::Json& service,bool check_port);
bool healthy(const lapilli::Json& service,long long pid);
}
