// Domain: intrusion
// What decides about every request at the gateway, in one of two ways: the request filter refuses the single request, the
// site cutoff closes the whole entrance at the first suspicious one. All of it may be called from any thread.
#pragma once

#include "intrusion/detection.hpp"

#include <lapilli/json.hpp>

#include <functional>
#include <string>

namespace excubitor::intrusion {

/** Writes one line about a request; throws when it cannot. */
using RecordAccess = std::function<void(const Access& access, int status, const Decision& decision)>;
using Warn = std::function<void(const std::string& message)>;

class Guard {
public:
    virtual ~Guard() = default;
    /** The status of a refused request. */
    [[nodiscard]] virtual int rejection_status() const = 0;
    /** The first fields of GET /api/v1/intrusion. */
    [[nodiscard]] virtual Json status() const = 0;
    [[nodiscard]] virtual bool blocked() const = 0;
    virtual void start() = 0;
    /** Waits for a report or a containment that is under way. */
    virtual void stop() = 0;
    /** Whether the request may go on. */
    virtual bool inspect(Access& access) = 0;
    /** What the origin answered. */
    virtual void response(const Access& access, int status) = 0;
};

} // namespace excubitor::intrusion
