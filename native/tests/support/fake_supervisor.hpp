// Domain: test-environment
// The supervisor for the tests of the service chains: ServiceLifecycleDeps::request.
#pragma once

#include "local_control/client.hpp"

#include <lapilli/json.hpp>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <functional>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

namespace excubitor::test {

/** Thread-safety: thread-safe, except `answer`. The supervisor: each step is told in turn once the test lets it. */
class Supervisor {
public:
    lapilli::Json operator()(const local_control::UnitRequest& request, const std::function<void(const lapilli::Json&)>& units, const local_control::ClientOptions& options) {
        std::unique_lock lock(mutex_);
        asked.push_back(request);
        changed_.notify_all();
        if (answer) {
            ++under_way_;
            most_ = std::max(most_, under_way_);
            lock.unlock();
            const lapilli::Json out = answer(request);
            lock.lock();
            --under_way_;
            return out;
        }
        while (true) {
            while (steps_.empty()) {
                if (changed_.wait_for(lock, std::chrono::milliseconds(10)) == std::cv_status::timeout && !options.keep_waiting()) throw std::runtime_error("timed out");
            }
            const lapilli::Json step = steps_.front();
            steps_.pop_front();
            if (step.contains("throw")) throw std::runtime_error(step.at("throw").get<std::string>());
            if (step.contains("state")) return step;
            lock.unlock();
            units(step);
            lock.lock();
        }
    }
    void tell(const std::string& step) {
        {
            std::lock_guard lock(mutex_);
            steps_.push_back(lapilli::json::parse(step));
        }
        changed_.notify_all();
    }
    std::vector<local_control::UnitRequest> requests(std::size_t count) {
        std::unique_lock lock(mutex_);
        changed_.wait_for(lock, std::chrono::seconds(10), [&] { return asked.size() >= count; });
        return asked;
    }

    /** Set before the first request: answers each at once, without steps. */
    std::function<lapilli::Json(const local_control::UnitRequest&)> answer;
    /** The most requests there were at one time. */
    int most() {
        std::lock_guard lock(mutex_);
        return most_;
    }

private:
    std::mutex mutex_;
    int under_way_ = 0;
    int most_ = 0;
    std::condition_variable changed_;
    std::deque<lapilli::Json> steps_;
    std::vector<local_control::UnitRequest> asked;
};

} // namespace excubitor::test
