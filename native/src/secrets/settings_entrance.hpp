// Domain: secrets
// Where the Vault and the settings of this site are changed: one place for each site, never two.
#pragma once

#include "common/env.hpp"

namespace excubitor::secrets {

enum class SettingsEntrance {
    /** Nowhere: a site that could have the signed-in entrance and has not turned it on. */
    none,
    /** The settings and Vault pages of the built page (frontend/dist), for this machine's own browser. */
    pages,
    /** /ui/vault: each change is approved by a person signed in with Cernere, and the supervisor writes it. */
    signed_in,
};

#ifdef __linux__
inline constexpr bool kSignedInBuilt = true;
#else
inline constexpr bool kSignedInBuilt = false;
#endif

/**
 * Where /ui/vault is built, the pages stay shut whether EXCUBITOR_SETTINGS=1 opens it or not: forgetting the variable
 * must not leave the entrance without a sign-in open. Elsewhere the pages are the only one; the variable asks for one
 * that is not there, so it shuts them.
 */
inline SettingsEntrance settings_entrance(const env::Reader& env, bool signed_in_built = kSignedInBuilt) {
    const bool wanted = env.get("EXCUBITOR_SETTINGS") == "1";
    if (signed_in_built) return wanted ? SettingsEntrance::signed_in : SettingsEntrance::none;
    return wanted ? SettingsEntrance::none : SettingsEntrance::pages;
}

} // namespace excubitor::secrets
