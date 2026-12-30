// Domain: local-control
#pragma once
#include <string>
#include <string_view>

namespace excubitor::startup {
// Keep the v1 IPC schema strict. Only these labels can be projected from the
// synthetic command on a failed native launch. Do not parse process output.
inline std::string stage(std::string_view command) {
    if (!command.starts_with("startup/")) return {};
    command.remove_prefix(8);
    for (const auto name : {"env-missing","vault-unavailable","authorization","build","executable",
                            "dependency","port-in-use","spawn","early-exit","health-unconfirmed","interrupted"})
        if (command==name) return name;
    return {};
}
}
