// Domain: secrets
// Stage 5f: post-authentication, metadata-only view. No storage, token parsing or value delivery.
#pragma once
#include <lapilli/json.hpp>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>

namespace excubitor::secrets {

// Supplied by a trusted verifier, never deserialized from a client request.
struct VerifiedCaller {
    bool loopback = false;
    std::optional<std::string> service;
};

class Reference {
    friend class ReferenceView;
    std::weak_ptr<const int> generation_;
    std::string service_;
    std::set<std::string> keys_;
};

struct ViewDecision {
    int status;
    std::string reason;
    std::optional<Reference> reference;
};

class ReferenceView {
public:
    // Replace the entire current binding. Only names survive this call. Null indicates
    // resolution failure and invalidates the old grant. Empty string values are valid.
    void replace(const std::string& service, const std::optional<lapilli::Json>& resolved);
    void revoke(const std::string& service);
    ViewDecision authorize(const VerifiedCaller& caller, const std::string& service,
                           const std::set<std::string>& requested = {}) const;
    std::optional<lapilli::Json> masked(const VerifiedCaller& caller, const Reference& reference) const;

private:
    struct Binding {
        std::shared_ptr<const int> generation;
        std::set<std::string> keys;
    };
    mutable std::mutex mutex_;
    std::map<std::string, Binding> bindings_;
};

} // namespace excubitor::secrets
