// Domain: scanner
#pragma once

#include "monitor/monitor.hpp"

#include <algorithm>
#include <chrono>
#include <limits>
#include <memory>
#include <optional>

namespace excubitor::monitor {

inline long long local_observation_max_age(long long interval_ms) {
    return std::max(90'000LL, std::clamp(interval_ms, 0LL, std::numeric_limits<long long>::max() / 3) * 3);
}

/** Age at collection time, absent when the round's clock readings are invalid. */
inline std::optional<long long> local_observation_age(const HealthRound& round, long long now) {
    if (round.completed_at <= 0 || round.completed_at > now || round.started_at > round.completed_at) return std::nullopt;
    return now - round.completed_at;
}

struct LocalObservationStatus {
    bool stale = true;
    std::optional<long long> last_ok_at;
};

/** Tracks the monitor's immutable rounds. Call under the snapshot mutex. */
class LocalObservation {
public:
    using Clock = std::chrono::steady_clock;

    void capture(const std::shared_ptr<const HealthRound>& round, long long now, Clock::time_point steady) {
        if (round == round_) {
            read(round, now, steady);
            return;
        }
        round_ = round;
        status_ = {};
        if (!round) return;
        const auto age = local_observation_age(*round, now);
        const auto limit = local_observation_max_age(round->interval_ms);
        if (!age || *age > limit) return;
        status_ = {false, round->completed_at};
        accepted_at_ = steady;
        remaining_ms_ = limit - *age;
    }

    LocalObservationStatus read(const std::shared_ptr<const HealthRound>& frame, long long now, Clock::time_point steady) {
        if (!status_.stale) {
            const auto observed = *status_.last_ok_at;
            const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(steady - accepted_at_).count();
            if (now < observed || now - observed > local_observation_max_age(round_->interval_ms) || elapsed > remaining_ms_) {
                status_.stale = true;
            }
        }
        return frame == round_ ? status_ : LocalObservationStatus{};
    }

private:
    std::shared_ptr<const HealthRound> round_;
    LocalObservationStatus status_;
    Clock::time_point accepted_at_;
    long long remaining_ms_ = 0;
};

} // namespace excubitor::monitor
