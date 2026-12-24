// Domain: garnet-app
// The passwords and addresses of garnet-app's users, from inside the backend (src/garnet-app/setup.ts). Garnet keeps nothing on
// disk, so there is no step on the server: each run makes the hashes and addresses again from the passwords.
#pragma once

#include "common/env.hpp"
#include "vault/vault.hpp"

#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace excubitor::garnet {

struct SetupDeps {
    vault::SharedVault* vault = nullptr;
    /** The catalog's port; nullopt without the entry. */
    std::function<std::optional<int>()> port;
    std::function<long long()> now_ms;
    const env::Reader* env = &env::process_reader();
};

class Setup {
public:
    explicit Setup(SetupDeps deps) : deps_(std::move(deps)) {}

    /** {installed, port, entries: [{name, set}]}: names only. */
    lapilli::Json status();
    /** Passwords for the users without one and those of `rotate`: {passwords_set, restart}. */
    lapilli::Json apply_users(const std::vector<std::string>& rotate);

private:
    SetupDeps deps_;
};

} // namespace excubitor::garnet
