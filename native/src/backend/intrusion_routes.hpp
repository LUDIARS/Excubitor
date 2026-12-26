// Domain: http-api
// The API of the public entrance's guard, the daily defense watch and the security reports (src/intrusion/runtime.ts, src/security-
// defense/runtime.ts, src/security-reports/router.ts):
//   GET  /api/v1/intrusion, POST /api/v1/intrusion/verify
//   GET  /api/v1/intrusion/defense, .../defense/reports, .../defense/network, .../defense/baseline/candidate
//   POST /api/v1/intrusion/defense/baseline/approve
//   GET  /api/v1/services/:code/security-report, POST the same
#pragma once

#include "backend/api_router.hpp"
#include "intrusion/runtime.hpp"
#include "security_reports/reports.hpp"

#include <functional>
#include <string>

namespace excubitor::backend {

void add_intrusion_routes(ApiRouter& router, intrusion::Runtime& runtime, std::function<long long()> now_ms);

struct SecurityReportDeps {
    /** data/security-reports */
    std::string folder;
    std::function<bool(const std::string& code)> exists;
    std::function<std::string()> new_id;
    std::function<long long()> now_ms;
};
void add_security_report_routes(ApiRouter& router, SecurityReportDeps deps);

} // namespace excubitor::backend
