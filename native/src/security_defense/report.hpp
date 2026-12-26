// Domain: intrusion
// The daily message (src/security-defense/report.ts, daily-delivery.ts): what was counted and what could not be watched, as plain
// observations. The day is claimed before anything is sent, so an uncertain delivery is never repeated.
#pragma once

#include "security_defense/store.hpp"

#include <functional>
#include <string>

namespace excubitor::security_defense {

/** At most 1950 UTF-16 units; the last two lines are always there. */
std::string daily_message(const std::string& site, const Json& data);

/** sent, already_attempted or unknown (it may have arrived all the same). */
std::string deliver_daily(DefenseStore& store, const std::string& day, const std::string& site, long long at,
                          const std::function<void(const std::string& message)>& send);

} // namespace excubitor::security_defense
