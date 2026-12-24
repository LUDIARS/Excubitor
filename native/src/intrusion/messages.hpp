// Domain: intrusion
// What Discord is told (src/intrusion/discord.ts): names from the settings and fixed words, never an address or a path that came
// from outside.
#pragma once

#include "intrusion/detection.hpp"
#include "intrusion/store.hpp"

#include <string>

namespace excubitor::intrusion {

std::string denial_message(const std::string& site, const Access& access, const std::string& reason);
std::string incident_message(const Incident& incident);

} // namespace excubitor::intrusion
