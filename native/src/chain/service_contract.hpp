// Domain: service-chain
// @spec サービスの作業チェーン / Concordia からの実行
// The messages of the common service operations, version 2 (AIFormat protocol/service-operations.md), as far as this service
// answers them: strict reading of a request, and what its chain looks like as `snapshot` and `result`. No state, no clock.
#pragma once

#include <portus/chain_host.hpp>
#include <portus/chain_message.hpp>
#include <portus/json.hpp>

#include <cstdint>
#include <optional>
#include <string>

namespace excubitor::chain {

inline constexpr std::uint16_t kServiceContractVersion = 2;
inline constexpr std::uint16_t kDescribe = 0x0301;
inline constexpr std::uint16_t kExecute = 0x0302;
inline constexpr std::uint16_t kGetStatus = 0x0303;
inline constexpr std::uint16_t kGetResult = 0x0304;
inline constexpr std::uint16_t kCancel = 0x0305;

/** The numbers of an error frame. */
enum class ServiceError : std::uint16_t {
    version_unsupported = 0x0301,
    unauthenticated = 0x0302,
    invalid_argument = 0x0303,
    forbidden = 0x0304,
    pin_mismatch = 0x0307,
    expired = 0x0308,
    idem_conflict = 0x0309,
    not_found = 0x030b,
    gone = 0x030c,
    cancel_unsupported = 0x030e,
    precondition_failed = 0x030f,
    not_ready = 0x0310,
    busy = 0x0311,
    unavailable = 0x0312,
};
const char* to_string(ServiceError error);
bool retryable(ServiceError error);

/** `target`: which declared function, and which of the caller's tries. */
struct ServiceTarget {
    /** `pin` as it came. */
    portus::Json pin;
    std::string kick;
    int attempt = 1;
};

/** What every request but Describe begins with. */
struct ServiceScope {
    std::string tenant;
    std::string project;
    std::string chain;
    std::string call;
    std::size_t unit_limit = 0;
};

struct DescribeRequest {
    std::string service;
    std::optional<std::string> wanted_revision;
};

struct ExecuteRequest {
    ServiceScope scope;
    ServiceTarget target;
    /** Kept for the record; nothing is allowed because of it. */
    portus::Json origin;
    std::string idem;
    std::string input_hash;
    portus::Json args;
    std::int64_t accept_by_ms = 0;
    std::int64_t deadline_ms = 0;
    std::int64_t wait_ms = 0;
};

/** GetStatus, GetResult and Cancel: which execution. */
struct ExecutionQuery {
    ServiceScope scope;
    ServiceTarget target;
    std::optional<std::string> execution;
    /** GetStatus */
    std::uint64_t min_seq = 0;
    /** GetResult */
    std::optional<std::string> result_id;
};

/** `problem` names the place and the reason, never the value. */
portus::ChainParsed<DescribeRequest> parse_describe(const portus::Json& params);
portus::ChainParsed<ExecuteRequest> parse_execute(const portus::Json& params);
/** `operation`: kGetStatus, kGetResult or kCancel. */
portus::ChainParsed<ExecutionQuery> parse_execution_query(std::uint16_t operation, const portus::Json& params);

/** What `inputHash` has to be for a request without a user. */
std::string input_hash_of(const std::string& requester, const ExecuteRequest& request);

/** An accepted Execute, as its messages name it. */
struct Execution {
    portus::ChainKey key;
    std::string tenant;
    std::string project;
    std::string kick;
    std::string idem;
    int attempt = 1;
    /** Made here. */
    std::string id;
    portus::Json pin;
    /** Of everything the same request has the same (chain and call aside). */
    std::string digest;
    portus::Json origin;
    std::int64_t accepted_at_ms = 0;
};

/** `root`: the row of the chain's `call`. */
portus::Json snapshot_of(const Execution& execution, const portus::ChainUnit& root, std::int64_t now_ms);
/** `ended`: the whole envelope of a chain that ended. */
portus::Json result_of(const Execution& execution, const portus::ChainEnvelope& ended);
/** The row of the envelope's `call`, null when it did not change. */
const portus::ChainUnit* root_of(const portus::ChainEnvelope& envelope);

} // namespace excubitor::chain
