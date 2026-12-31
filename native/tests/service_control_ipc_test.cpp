// Domain: local-control
#include "backend/service_control_ipc.hpp"
#include "support/test_support.hpp"
#include <lapilli/test/check.hpp>
using namespace excubitor;

LAPILLI_TEST("Isolated control refuses proxy requests and non-fixture targets before IPC") {
    test::TempDir dir;
    backend::IsolatedControl control(dir.str());
    backend::LocalRequest req{};
    req.method = "POST";
    req.host = "localhost:12345";
    req.json_media = true;
    req.proxied = true;
    auto send = [&] { return control.submit(req,R"({"action":"start"})",{},"op-001"); };
    LAPILLI_CHECK_EQ(send().status,403);
    req.proxied = false;
    req.target = req.path = "/api/v1/services/other/control";
    LAPILLI_CHECK_EQ(send().status,404);
    req.target = req.path = "/api/v1/services/demo/control";
    auto failure = send();
    LAPILLI_CHECK_EQ(failure.status,503);
    LAPILLI_CHECK(failure.body.find(dir.str()) == std::string::npos);
}
