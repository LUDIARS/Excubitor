// Domain: env-management-and-injection
// Which required names a value outside the Vault may satisfy: a public setting in the service's own
// catalog `env` (told by the end of the name and the form of the value), and what Excubitor itself
// hands every service (the global env and the topology). Whatever could carry a credential stays
// with the Vault.
// @spec spec/feature/runtime-env.md
#pragma once

#include <lapilli/json.hpp>

#include <cstdint>
#include <string>

namespace excubitor::process {

/** The names that are only ever read from the Vault: connection strings, signing and encryption keys, passkey origins. */
bool is_vault_only_name(const std::string& name);

/**
 * Whether the catalog `env` may satisfy `name`: an address (_HOST, _PORT, _ENV, _URL), a time limit (_TIMEOUT_MS) or a
 * place (_DATA_DIR, _REVIEW_ROOT, _CHILD_FILE) at the end, and no word for a secret or for where one is kept.
 */
bool is_public_setting_name(const std::string& name);

/** Global env, then the topology over it: what every start receives (resolve_inject_env). */
lapilli::Json provided_env(const lapilli::Json& global_env, const lapilli::Json& topology);

struct PublicValue {
    enum class State : std::uint8_t {
        /** No value outside the Vault, or a name that only the Vault may satisfy. */
        none,
        /** There is a value, but not of a form that is certain to be public. */
        refused,
        usable,
    };
    State state = State::none;
    /** Only when usable. */
    std::string value;
};

/**
 * The value the child would receive for `name` without the Vault, judged by the rules above. The
 * catalog's own `env` hides what Excubitor provides, as it does in the child. A name the service declares as a
 * secret (`requires_secret`, `cernere_launch_credentials`) or per run (`ephemeral_env`) has none.
 */
PublicValue public_value(const lapilli::Json& service, const lapilli::Json& provided, const std::string& name);

} // namespace excubitor::process
