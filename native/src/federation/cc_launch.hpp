// Domain: federation
#pragma once
#include "db/sqlite.hpp"
#include "local_control/client.hpp"
#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace excubitor::federation::cc_launch {

// Internal input only. No public listener or trust in headers on the admin socket.
// The transport must supply the actual method/path, TLS result and raw signed body.
struct Request {
    bool https=false;
    std::string method, path, mode, subject, audience, nonce, body;
    std::int64_t timestamp_ms{};
    std::array<unsigned char,64> proof{};
};

// From trusted configuration and *authenticated*, active Cr introspection only.
// The resolver must check enabled peer identity, fresh catalog ownership,
// coverage, update source and existing operation preflight. No wildcard grants.
struct Permit {
    std::string configured_cc, local_ex;
    std::string subject, audience, action, resource;
    std::int64_t issued_ms{}, expires_ms{};
    std::array<unsigned char,32> confirmation_key{};
    bool registered_peer=false, native_target_enabled=false, covered=false, preflight_ok=false;
};
using Resolve=std::function<std::optional<Permit>(std::string_view bearer,
    const std::string& code,const std::string& action)>;

enum class Result { denied, replay, unavailable, completed, failed, indeterminate };

// One existing owner connection per call. A missing resolver always denies.
// No remote choice of target host, IPC endpoint, executable, actor or operation ID.
Result dispatch(db::Database& owner,const local_control::ClientOptions& local,
                const Resolve& resolve,const Request& request,std::string_view bearer);
}
