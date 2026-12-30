// Domain: local-control
#pragma once
#include "supervisor/request.hpp"
#include "secrets/config_store.hpp"

namespace excubitor::supervisor {
// Called before env resolution, before replacing a child and at spawn.
void verify_runtime(const Json& service,const Request& request,secrets::ConfigStore& config,bool consume);
}
