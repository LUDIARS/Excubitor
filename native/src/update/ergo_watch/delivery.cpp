// Domain: update
#include "update/ergo_watch/delivery.hpp"

#include "common/json_fields.hpp"
#include "daily/daily_scheduler.hpp"
#include "process/process_log.hpp"
#include "supervisor/deploy_notice.hpp"
#include "update/ergo_watch/messages.hpp"

#include <map>

namespace excubitor::ergo_watch {
namespace {

using fields::text_or_empty;

constexpr std::size_t kBatchSize = 20;

/** Private hosts by their code: private wins when two checkouts say the same code. */
std::map<std::string, bool> private_hosts(const std::vector<HostReport>& hosts) {
    std::map<std::string, bool> all;
    for (const auto& [host, report] : hosts) {
        if (!report.is_null()) all[text_or_empty(report, "host")] |= host.is_private;
    }
    return all;
}

Json message_of(const char* channel, const std::string& content) {
    Json message = Json::object();
    message["channel"] = channel;
    message["content"] = content;
    return message;
}

/** One POST of a batch: whether to go on with the next one. */
bool post_batch(const Json& batch, const env::Reader& env, const Fetch& fetch, Sent& result) {
    Json body = Json::object();
    body["source"] = "ergo-watch";
    body["runId"] = batch["run_id"];
    body["messages"] = batch["messages"];
    auto request = supervisor::concordia_request(env, "/v1/events/package-updates", body);
    request.redirect = lapilli::http::RedirectMode::follow;
    lapilli::http::ClientResponse response;
    try {
        response = fetch(request);
    } catch (const std::exception& failed) {
        result.error = std::string("concordia unreachable: ") + failed.what();
        return false;
    }
    if (response.status == 400) {
        result.error = "concordia rejected the batch (HTTP 400)";
        return true;
    }
    Json payload;
    try {
        payload = response.json();
    } catch (const lapilli::json::JsonError&) {
        // An answer without a readable body says nothing more than its status.
    }
    if (!response.ok()) {
        const auto reason = fields::text(payload, "error");
        result.error = "concordia HTTP " + std::to_string(response.status) + (reason ? " " + *reason : "");
        return false;
    }
    if (fields::is_true(payload, "pending")) {
        // Taken: Concordia posts the rest by itself.
        result.sent += static_cast<long long>(batch["messages"].size());
        return true;
    }
    result.sent += static_cast<long long>(fields::number(payload, "delivered").value_or(0));
    if (const auto& failed = fields::list(payload, "failed"); !failed.empty()) {
        result.error = "concordia could not post " + std::to_string(failed.size()) + " message(s)";
        return false;
    }
    return true;
}

} // namespace

DeliveryPlan plan_delivery(const PlanInput& input) {
    const auto hosts = private_hosts(input.hosts);
    const auto is_private = [&hosts](const Json& event) {
        const auto host = hosts.find(text_or_empty(event, "host"));
        return fields::is_true(event, "private") || host == hosts.end() || host->second;
    };
    DeliveryPlan plan;
    for (const bool for_private : {false, true}) {
        for (const auto& event : input.events) {
            if (is_private(event) != for_private) continue;
            ++(for_private ? plan.private_events : plan.public_events);
            for (const auto& content : format_event_message(event)) plan.messages.push_back(message_of(for_private ? "private" : "public", content));
        }
    }
    if (!is_summary_due(input.state, input.now_ms, input.summary_hour)) return plan;
    plan.summary_date = local_date(input.now_ms);
    for (const bool for_private : {false, true}) {
        const char* const channel = for_private ? "private" : "public";
        std::vector<Json> reports;
        for (const auto& [host, report] : input.hosts) {
            if (!report.is_null() && hosts.at(text_or_empty(report, "host")) == for_private) reports.push_back(report);
        }
        const long long new_events = static_cast<long long>(fields::number(input.state["since_summary"], channel).value_or(0)) +
                                     (for_private ? plan.private_events : plan.public_events);
        if (for_private && reports.empty() && new_events == 0) continue;
        for (const auto& content : format_daily_summary(*plan.summary_date, new_events, reports, input.sources)) plan.messages.push_back(message_of(channel, content));
    }
    return plan;
}

std::string new_run_id(long long now_ms, const std::string& random_hex) {
    std::string stamp;
    for (const char c : process::iso_time(now_ms).substr(0, 19)) {
        if (c != '-' && c != ':') stamp += c;
    }
    return "ergo-watch-" + stamp + "Z-" + random_hex.substr(0, 8);
}

Json queue_batches(const Json& state, const std::string& run_id, const Json& messages) {
    Json batches = fields::list(state, "concordia_outbox");
    Json fresh = Json::array();
    // Messages a webhook could not take, from before the delivery was switched to Concordia.
    for (const Json* list : {&fields::list(state, "outbox"), &messages}) {
        for (const auto& message : *list) {
            Json converted = Json::object();
            converted["text"] = message["content"];
            converted["private"] = message["channel"] == "private";
            fresh.push_back(std::move(converted));
        }
    }
    const bool several = fresh.size() > kBatchSize;
    for (std::size_t start = 0; start < fresh.size(); start += kBatchSize) {
        Json batch = Json::object();
        batch["run_id"] = several ? run_id + "#" + std::to_string(start / kBatchSize + 1) : run_id;
        batch["messages"] = Json::array();
        for (std::size_t i = start; i < fresh.size() && i < start + kBatchSize; ++i) batch["messages"].push_back(fresh[i]);
        batches.push_back(std::move(batch));
    }
    return batches;
}

Sent deliver_to_concordia(const Json& batches, const env::Reader& env, const Fetch& fetch) {
    Sent result;
    for (std::size_t i = 0; i < batches.size(); ++i) {
        if (post_batch(batches[i], env, fetch, result)) continue;
        for (; i < batches.size(); ++i) result.unsent.push_back(batches[i]);
    }
    return result;
}

Sent deliver_to_discord(const Json& messages, const Webhooks& webhooks, const Fetch& fetch) {
    const auto url_of = [&webhooks](const Json& message) { return message["channel"] == "private" ? webhooks.for_private : webhooks.for_public; };
    Sent result;
    for (const auto& message : messages) {
        const std::string url = url_of(message);
        if (url.empty()) {
            if (!result.error) ++result.withheld;
            continue;
        }
        if (!result.error) {
            try {
                daily::send_discord_webhook(url, message["content"].get<std::string>(), fetch);
                ++result.sent;
                continue;
            } catch (const std::exception& failed) {
                result.error = failed.what();
            }
        }
        result.unsent.push_back(message);
    }
    return result;
}

} // namespace excubitor::ergo_watch
