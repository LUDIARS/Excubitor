// Domain: http-api
#pragma once
#include "backend/http_relay.hpp"

namespace excubitor::backend {
// Only the guarded, writable local administration route may call this.
LocalResponse daily_recover(const std::string& path,const std::string& id);
LocalResponse supervised_daily_save(const std::string& path,std::string_view body);
LocalResponse daily_save(const std::string& path,std::string_view body);
}
