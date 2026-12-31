// Domain: http-api
#pragma once
#include "backend/http_relay.hpp"
#include "backend/service_control.hpp"
#include <chrono>

namespace excubitor::backend {
// Compiled only into the isolated control test. Neither endpoint nor operation
// identity can come from a request. The Supervisor independently pins demo.
class IsolatedControl {
public:
    explicit IsolatedControl(const std::string& test_root, bool disabled=false);
    LocalResponse submit(const LocalRequest& request, std::string_view body,
                         std::optional<std::string> actor, const std::string& internal_id) const;
private:
    const std::string endpoint_;
    const Json catalog_;
};
} // namespace excubitor::backend
