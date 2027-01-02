// Domain: local-control
#include "backend/service_control.hpp"
#include <lapilli/test/check.hpp>
using namespace excubitor::backend;

LAPILLI_TEST("Control requires one unambiguous enabled target and one action") {
    Json catalog{{"services",Json::array({Json{{"code","demo"},{"disabled",false}}})}};
    ControlInput input{ControlGuard::allowed,"demo",R"({"action":"start"})",{},"op-001"};
    LAPILLI_CHECK(std::holds_alternative<Json>(plan_service_control(input,catalog)));
    LAPILLI_CHECK(!strict_control_json(R"({"action":"start","action":"stop"})"));
    catalog["services"][0]["disabled"] = true;
    LAPILLI_CHECK(std::get<ControlDiagnostic>(plan_service_control(input,catalog)).reason == "service_disabled");
    catalog["services"].push_back(Json{{"code","demo"}});
    LAPILLI_CHECK(std::get<ControlDiagnostic>(plan_service_control(input,catalog)).reason == "ambiguous_target");
    LAPILLI_CHECK_EQ(diagnose_service_control("op-001",{}).status,503);
}
