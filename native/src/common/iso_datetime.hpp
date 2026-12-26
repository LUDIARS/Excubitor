// Domain: shared-primitives
// z.string().datetime() (zod 3): "2026-01-02T03:04[:05[.678]]Z", a day that exists.
#pragma once

#include <optional>
#include <string>

namespace excubitor {

bool is_iso_datetime(const std::string& text);

/** Date.parse of such a text; nullopt for any other. */
std::optional<long long> parse_iso_datetime(const std::string& text);

} // namespace excubitor
