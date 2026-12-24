// Domain: http-api
// @spec Service security reports
// The security reports people and agents write about a service (src/security-reports/schema.ts, store.ts): one JSON file each under
// data/security-reports/<service>, never changed afterwards. The newest is shown.
#pragma once

#include <lapilli/json.hpp>

#include <optional>
#include <string>

namespace excubitor::security_reports {

using Json = lapilli::Json;

/** What a report may be about; it becomes a folder's name. */
bool is_service_code(const std::string& text);
/** The report as it is kept, without what the store adds; nullopt when something is missing or wrong. */
std::optional<Json> parse_input(const Json& body);

class ReportStore {
public:
    explicit ReportStore(std::string folder) : folder_(std::move(folder)) {}

    /** The stored report. Throws. */
    [[nodiscard]] Json save(const std::string& code, const Json& input, const std::string& id, long long now) const;
    /** null without one. Throws when the newest cannot be read. */
    [[nodiscard]] Json latest(const std::string& code) const;

private:
    std::string folder_;
};

} // namespace excubitor::security_reports
