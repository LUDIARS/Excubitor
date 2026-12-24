// Domain: intrusion
// native/tests/fixtures/intrusion.json (scripts/native/make-intrusion-fixtures.ts) read for the tests of stage 5h.
#pragma once

#include "common/json_fields.hpp"
#include "intrusion/detection.hpp"
#include "support/test_support.hpp"

#include <lapilli/json.hpp>

#include <optional>
#include <string>
#include <vector>

namespace excubitor::test {

using lapilli::Json;

inline const Json& guard_fixture(const char* part) {
    static const Json kAll = lapilli::json::parse(fixture("intrusion.json"));
    return kAll.at(part);
}

inline std::string text_of(const Json& value, const char* key) { return fields::text_or_empty(value, key); }

inline intrusion::Access access_of(const Json& value) {
    intrusion::Access out;
    out.service = text_of(value, "service");
    out.hostname = text_of(value, "hostname");
    out.client_ip = text_of(value, "clientIp");
    out.country = text_of(value, "country");
    out.path = text_of(value, "path");
    out.method = text_of(value, "method");
    out.at = value.at("at").get<long long>();
    out.request_id = text_of(value, "requestId");
    out.cf_ray = fields::text(value, "cfRay");
    out.foreign_paths = fields::list(value, "foreignCountryPaths").get<std::vector<std::string>>();
    out.foreign_header = fields::is_true(value, "foreignCountryHeaderPresent");
    out.source_paths = fields::list(value, "foreignSourcePaths").get<std::vector<std::string>>();
    out.source_matched = fields::is_true(value, "foreignSourceMatched");
    return out;
}

/** {source, action, reason} or null */
inline Json decision_json(const std::optional<intrusion::Decision>& decision) {
    if (!decision) return nullptr;
    Json out = Json::object();
    out["source"] = decision->source;
    out["action"] = decision->action;
    out["reason"] = decision->reason;
    return out;
}

/** The value without regard to the order of keys. */
inline std::string same(const Json& value) { return nlohmann::json::parse(value.dump()).dump(); }

} // namespace excubitor::test
