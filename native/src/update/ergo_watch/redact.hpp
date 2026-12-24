// Domain: update
// What must not reach a channel (src/update/ergo-watch/redact.ts): credentials, URLs, local paths and long
// hex runs are taken out of every text that came from outside.
#pragma once

#include <string>
#include <vector>

namespace excubitor::ergo_watch {

std::string redact_value(const std::string& value);
/** What redact_value would take out. */
std::vector<std::string> find_secret_leaks(const std::string& text);

} // namespace excubitor::ergo_watch
