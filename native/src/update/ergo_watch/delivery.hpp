// Domain: update
// Where Ergo's news goes (src/update/ergo-watch/{routing,plan,concordia-batches,concordia-deliver,deliver}.ts):
// public or private, then to Concordia (POST /v1/events/package-updates) or straight to a Discord webhook.
// What could not be sent stays in the state and goes first the next time.
#pragma once

#include "common/env.hpp"
#include "update/ergo_watch/documents.hpp"

#include <lapilli/http/client.hpp>

#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace excubitor::ergo_watch {

using Fetch = std::function<lapilli::http::ClientResponse(const lapilli::http::ClientRequest&)>;

struct PlanInput {
    /** The events of this run. */
    Json events = Json::array();
    std::vector<HostReport> hosts;
    Json sources;
    Json state;
    long long now_ms = 0;
    int summary_hour = 9;
};

struct DeliveryPlan {
    /** [{channel: "public" | "private", content}] */
    Json messages = Json::array();
    long long public_events = 0;
    long long private_events = 0;
    /** Set when the messages hold the day's summary. */
    std::optional<std::string> summary_date;
};

/** An event is public only when it is not private and its host is known to be public. */
DeliveryPlan plan_delivery(const PlanInput& input);

struct Sent {
    long long sent = 0;
    /** Discord: messages of a channel without a webhook. */
    long long withheld = 0;
    /** What is left, for the state. */
    Json unsent = Json::array();
    std::optional<std::string> error;
};

/** ergo-watch-20261015T000000Z-<8 hex digits> */
std::string new_run_id(long long now_ms, const std::string& random_hex);

/**
 * What the state still holds, then the new messages, 20 a batch: [{run_id, messages: [{text, private}]}]. A
 * batch keeps its run_id when it is sent again: Concordia knows by it what it posted already.
 */
Json queue_batches(const Json& state, const std::string& run_id, const Json& messages);
/** Stops at the first batch Concordia did not take whole; one it refuses (HTTP 400) is dropped. */
Sent deliver_to_concordia(const Json& batches, const env::Reader& env, const Fetch& fetch);

struct Webhooks {
    std::string for_public;
    std::string for_private;
};
/** Stops at the first message that fails. */
Sent deliver_to_discord(const Json& messages, const Webhooks& webhooks, const Fetch& fetch);

} // namespace excubitor::ergo_watch
