// Domain: http-api
// Exclusive native observation ownership. No automatic fallback.
#pragma once
#include "backend/health_cache.hpp"


namespace excubitor::backend {

// Held across database setup, child lifetime and shutdown. A persistent file
// in the data directory identifies the lock even when two ports are used.
class BackendLease {
public:
    explicit BackendLease(const std::string& root);
    ~BackendLease();
    BackendLease(const BackendLease&) = delete;
    BackendLease& operator=(const BackendLease&) = delete;
private:
#ifdef _WIN32
    void* handle_ = nullptr;
#else
    int fd_ = -1;
#endif
};

class ObservationOwner {
public:
    enum class Mode { isolated_native };
    explicit ObservationOwner(Mode mode);
    Mode mode() const { return mode_; }
    ~ObservationOwner();
    ObservationOwner(const ObservationOwner&) = delete;
    ObservationOwner& operator=(const ObservationOwner&) = delete;
private:
    const Mode mode_;
};
} // namespace excubitor::backend
