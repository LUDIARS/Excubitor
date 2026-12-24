// Domain: intrusion
#include "security_defense/defense.hpp"

#include "common/iso_datetime.hpp"
#include "common/json_fields.hpp"
#include "security_defense/report.hpp"

#include <lapilli/js_math.hpp>

#include <algorithm>
#include <cmath>

namespace excubitor::security_defense {
namespace {

constexpr long long kSampleMs = 300000;

/** Number(text) of a stored time; 0 for none. */
long long stored_time(const std::optional<std::string>& text) {
    const double value = lapilli::js_math::js_to_number(text.value_or(""));
    return std::isfinite(value) ? static_cast<long long>(value) : 0;
}

bool is_day(const std::string& text) { return text.size() == 10 && is_iso_datetime(text + "T00:00Z"); }

} // namespace

Defense::Defense(DefenseOptions options)
    : options_(std::move(options)),
      store_(options_.database_path),
      baseline_(store_),
      observer_(store_, baseline_, options_.sources, options_.now_ms()),
      policy_(options_.config),
      task_({[this] { tick(); }, [] { return std::chrono::seconds(60); }, [](const std::string&) {}}) {
    const long long now = options_.now_ms();
    const auto first = store_.state("first_observed");
    if (!first) store_.set_state("first_observed", std::to_string(now));
    first_observed_ = first ? stored_time(first) : now;
    store_.coverage(now, "runtime", "startup_partial_day");
}

Defense::~Defense() { stop(); }

void Defense::start() { task_.start(); }
void Defense::stop() { task_.stop(); }

void Defense::tick() {
    std::string state = "running";
    try {
        round(options_.now_ms());
    } catch (const std::exception&) {
        state = "failed";
        options_.log(40, "security defense collection or persistence failed; coverage is incomplete", Json::object());
    }
    std::lock_guard lock(mutex_);
    state_ = state;
}

void Defense::round(long long now) {
    std::optional<long long> last;
    {
        std::lock_guard lock(mutex_);
        last = last_sample_;
    }
    if (!last || now - *last >= kSampleMs) {
        const long long previous = stored_time(store_.state("last_sample"));
        if (previous != 0 && now - previous > 2 * kSampleMs) store_.coverage(now, "runtime", "observation_gap");
        observer_.sample(now);
        {
            std::lock_guard lock(mutex_);
            last_sample_ = now;
        }
        store_.set_state("last_sample", std::to_string(now));
        store_.coverage(now, "runtime", "healthy");
        const auto& services = options_.config.services;
        const bool sign_ins = std::any_of(services.begin(), services.end(), [](const ServiceLimits& limits) { return !limits.auth_paths.empty(); });
        store_.coverage(now, "authentication_routes", sign_ins ? "partially_configured" : "unconfigured");
    }
    const auto day = report_day(now, options_.config.daily_hour_jst);
    if (day && *day >= jst_day(first_observed_) && deliver_daily(store_, *day, options_.site, now, options_.send) == "unknown") {
        options_.log(40, "security daily delivery is uncertain; retained locally without automatic resend", Json::object());
    }
    store_.prune(now);
}

void Defense::count(const intrusion::Access& access, int status, const intrusion::Decision& decision) {
    store_.count(access.at, access.service, decision.reason, decision.action, status);
}

void Defense::record_failed() { store_.coverage(options_.now_ms(), "gateway_evidence", "failed"); }

Json Defense::status() {
    Json out = Json::object();
    {
        std::lock_guard lock(mutex_);
        out["state"] = state_;
        out["mode"] = options_.config.enforce ? "enforce" : "observe";
        out["site"] = options_.site;
        out["lastSample"] = fields::or_null(last_sample_);
    }
    out["dailyHourJst"] = options_.config.daily_hour_jst;
    out["baseline"] = baseline_.status();
    out["configuredServices"] = Json::array();
    for (const ServiceLimits& limits : options_.config.services) {
        Json row = Json::object();
        row["service"] = limits.service;
        row["authRoutes"] = limits.auth_paths.size();
        out["configuredServices"].push_back(std::move(row));
    }
    out["coverage"] = store_.coverage_rows(jst_day(options_.now_ms()));
    out["limits"] = Json::array();
    for (const char* limit : {"local-host-only", "periodic-observation", "no-cf-edge-logs", "not-a-compromise-verdict"}) out["limits"].push_back(limit);
    return out;
}

Json Defense::reports() {
    Json rows = Json::array();
    for (const SavedReport& report : store_.reports()) {
        Json row = Json::object();
        row["day"] = report.day;
        row["delivery"] = report.delivery;
        row["report"] = lapilli::json::parse(report.body);
        rows.push_back(std::move(row));
    }
    Json out = Json::object();
    out["reports"] = std::move(rows);
    return out;
}

std::optional<Json> Defense::network(const std::optional<std::string>& asked) {
    const std::string day = asked.value_or(jst_day(options_.now_ms()));
    if (!is_day(day)) return std::nullopt;
    Json out = Json::object();
    out["day"] = day;
    out["network"] = store_.network_rows(day);
    out["coverage"] = Json::array();
    for (const Json& row : store_.coverage_rows(day)) {
        if (fields::text_or_empty(row, "source") == "network_evidence") out["coverage"].push_back(row);
    }
    out["limitations"] = Json::array();
    for (const char* limit : {"historical-hashes-cannot-be-reversed", "periodic-snapshot-attribution-not-per-packet"}) out["limitations"].push_back(limit);
    return out;
}

} // namespace excubitor::security_defense
