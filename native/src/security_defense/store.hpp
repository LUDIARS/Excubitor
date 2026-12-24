// Domain: intrusion
// data/security-defense.sqlite (src/security-defense/store.ts), the file the Node version keeps too: counts and findings of each day
// (Japan time), what could be watched and what not, and the daily reports. At most 1000 different entries a day in each table that
// others can fill; 90 days are kept.
#pragma once

#include "db/shared_database.hpp"
#include "netwatch/destinations.hpp"

#include <lapilli/json.hpp>

#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace excubitor::security_defense {

using Json = lapilli::Json;

/** The day in Japan: "2026-01-31". */
std::string jst_day(long long at);
/** The day before, once the hour has come; else nothing is to be reported yet. */
std::optional<std::string> report_day(long long at, int hour);

/** A suspicious destination as it may be kept (network-evidence.ts); nullopt for one that is none. */
std::optional<Json> network_evidence(const netwatch::AssessedDestination& found);

struct SavedReport {
    std::string day;
    /** attempted_unknown or sent */
    std::string delivery;
    std::string body;
};

class DefenseStore {
public:
    /** Makes the folder and the tables. Throws. */
    explicit DefenseStore(const std::string& path);

    void count(long long at, const std::string& service, const std::string& reason, const std::string& action, int status);
    void metric(long long at, const std::string& name, long long value);
    void finding(long long at, const std::string& rule, const std::string& asset);
    void coverage(long long at, const std::string& source, const std::string& state);
    void network(long long at, const Json& evidence);

    /** Newest first, each with firstAt, lastAt and count. */
    [[nodiscard]] Json network_rows(const std::string& day);
    /** [{source, state, count, firstAt, lastAt}] */
    [[nodiscard]] Json coverage_rows(const std::string& day);
    /** {day, network, counts, findings, coverage, metrics} */
    [[nodiscard]] Json data(const std::string& day);

    [[nodiscard]] std::optional<std::string> state(const std::string& key);
    void set_state(const std::string& key, const std::string& value);

    /** False when the day was tried already. */
    bool claim_report(const std::string& day, const std::string& body);
    void delivered(const std::string& day);
    /** The last 30. */
    [[nodiscard]] std::vector<SavedReport> reports();
    void prune(long long now);

private:
    std::unique_ptr<db::SharedDatabase> database_;
};

} // namespace excubitor::security_defense
