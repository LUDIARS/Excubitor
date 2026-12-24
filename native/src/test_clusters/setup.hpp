// Domain: test-clusters
// The credentials of the test clusters, from inside the backend (src/test-clusters/setup.ts, accounts.ts). pg-test gets the role's
// SCRAM verifier and garnet-test the user's hash; the addresses go to the services that run DB tests.
#pragma once

#include "vault/vault.hpp"

#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace excubitor::test_clusters {

inline constexpr const char* kPgTestCode = "pg-test";

struct SetupDeps {
    vault::SharedVault* vault = nullptr;
    /** The catalog's port of a service; nullopt without the entry. */
    std::function<std::optional<int>(const std::string& code)> port;
    std::function<long long()> now_ms;
};

class Setup {
public:
    explicit Setup(SetupDeps deps) : deps_(std::move(deps)) {}

    /** {ports, entries: [{name, set}]}: names only. */
    lapilli::Json status();
    /** Missing passwords and those of `rotate` ("pg-test", "garnet-test"): {passwords_set, restart}. */
    lapilli::Json apply_credentials(const std::vector<std::string>& rotate);

private:
    SetupDeps deps_;
};

} // namespace excubitor::test_clusters
