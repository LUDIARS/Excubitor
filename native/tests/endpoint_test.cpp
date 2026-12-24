// Domain: local-control
// Expected names recorded from src/local-control/endpoint.ts (Node v22).
#include "lapilli/test/check.hpp"
#include "local_control/endpoint.hpp"

#include <map>

using namespace excubitor;
using namespace excubitor::local_control;

namespace {

class FakeEnv final : public env::Reader {
public:
    explicit FakeEnv(std::map<std::string, std::string> values) : values_(std::move(values)) {}
    [[nodiscard]] std::optional<std::string> get(std::string_view name) const override {
        auto it = values_.find(std::string(name));
        if (it == values_.end()) return std::nullopt;
        return it->second;
    }

private:
    std::map<std::string, std::string> values_;
};

std::string windows_name(const FakeEnv& env, long uid) {
    return windows_pipe_name(windows_account(env, uid), service_name(env, "Excubitor"));
}

} // namespace

LAPILLI_TEST("windows pipe name hashes lower-cased account and service") {
    LAPILLI_CHECK_EQ(windows_name(FakeEnv({{"USERDOMAIN", "MELPOT"}, {"USERNAME", "Alice"}}), 0),
                     std::string("\\\\.\\pipe\\excubitor-control-v1-b2fb28df74bf653e"));
}

LAPILLI_TEST("EXCUBITOR_SERVICE_NAME is trimmed and changes the pipe") {
    FakeEnv env({{"USERDOMAIN", "MELPOT"}, {"USERNAME", "Alice"}, {"EXCUBITOR_SERVICE_NAME", "  ExcubitorNative "}});
    LAPILLI_CHECK_EQ(windows_name(env, 0), std::string("\\\\.\\pipe\\excubitor-control-v1-a84fdb8b3d990ad3"));
    LAPILLI_CHECK_EQ(service_name(FakeEnv({{"EXCUBITOR_SERVICE_NAME", "   "}}), "Excubitor"), std::string("Excubitor"));
}

LAPILLI_TEST("account falls back to USER, then to uid-<n>") {
    LAPILLI_CHECK_EQ(windows_name(FakeEnv({{"USER", "bob"}}), 0),
                     std::string("\\\\.\\pipe\\excubitor-control-v1-fca4d49b76978dee"));
    LAPILLI_CHECK_EQ(windows_name(FakeEnv({}), 7), std::string("\\\\.\\pipe\\excubitor-control-v1-ce691dd40fe4d8a1"));
    LAPILLI_CHECK_EQ(windows_account(FakeEnv({{"USERDOMAIN", ""}, {"USERNAME", "x"}}), 0), std::string("x"));
}

#ifdef _WIN32
LAPILLI_TEST("non-ASCII account names are lower-cased as toLocaleLowerCase('en-US')") {
    LAPILLI_CHECK_EQ(windows_name(FakeEnv({{"USERDOMAIN", "\xC3\x84" "BC"}, {"USERNAME", "\xC3\x9Cn\xC3\xAF"}}), 0),
                     std::string("\\\\.\\pipe\\excubitor-control-v1-e0f621b29b2f57d5"));
}
#endif

LAPILLI_TEST("EXCUBITOR_CONTROL_ENDPOINT wins when non-empty") {
    LAPILLI_CHECK_EQ(endpoint(FakeEnv({{"EXCUBITOR_CONTROL_ENDPOINT", "custom"}}), 0), std::string("custom"));
    LAPILLI_CHECK(endpoint(FakeEnv({{"EXCUBITOR_CONTROL_ENDPOINT", ""}}), 0) != "");
}

#ifndef _WIN32
LAPILLI_TEST("posix socket lives in XDG_RUNTIME_DIR or the temp directory") {
    LAPILLI_CHECK_EQ(endpoint(FakeEnv({{"XDG_RUNTIME_DIR", "/run/user/1000/"}}), 1000),
                     std::string("/run/user/1000/excubitor-control-v1-1000.sock"));
    LAPILLI_CHECK_EQ(endpoint(FakeEnv({{"TMPDIR", "/var/tmp/"}}), 501), std::string("/var/tmp/excubitor-control-v1-501.sock"));
    LAPILLI_CHECK_EQ(endpoint(FakeEnv({}), 0), std::string("/tmp/excubitor-control-v1-0.sock"));
}
#endif

LAPILLI_TEST("named pipe detection") {
    LAPILLI_CHECK(is_windows_named_pipe("\\\\.\\pipe\\x"));
    LAPILLI_CHECK(!is_windows_named_pipe("/tmp/x.sock"));
}
