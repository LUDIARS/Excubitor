// Domain: federation
// The head office tells Discord of peers that stopped answering and of the alerts the nodes report about their
// own disks, memory and CPU (src/federation/alert-notifier.ts). What was told is remembered only once Discord
// took it, so a failed message is sent again after the next round.
#pragma once

#include <lapilli/json.hpp>

#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace excubitor::federation {

using lapilli::Json;

struct AlertObservation {
    /** The peer's id, "self" for this node. */
    std::string id;
    std::string node;
    std::string status;
    std::optional<std::string> error;
    /** The alerts it reported; null when it reported none of either kind. */
    Json alerts = nullptr;
};

/** Used from one thread. */
class AlertNotifier {
public:
    /** Throws what `send` throws; the rest of the round is then left to the next one. */
    void notify(const std::vector<AlertObservation>& observations, long long now_ms, long long down_after_ms,
                const std::function<void(const std::string& text)>& send);

private:
    using Send = std::function<void(const std::string& text)>;
    struct State {
        std::optional<long long> down_since;
        bool down_told = false;
        bool blocked_told = false;
        /** key -> level */
        std::map<std::string, std::string> told;
        /** The keys in the order they were told. */
        std::vector<std::string> order;
    };
    static void blocked(const AlertObservation& seen, State& state, const Send& send);
    static void unreachable(const AlertObservation& seen, State& state, long long now_ms, long long down_after_ms, const Send& send);
    static void recovered(const AlertObservation& seen, State& state, long long now_ms, const Send& send);
    static void resources(const AlertObservation& seen, State& state, const Send& send);

    std::map<std::string, State> states_;
};

} // namespace excubitor::federation
