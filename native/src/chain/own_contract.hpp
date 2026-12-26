// Domain: service-chain
// @spec サービスの作業チェーン / ほかのサービスへの自分の契約
// Contract 0x0d: what other services ask Excubitor for that Execute (0x03) does not carry (spec/interface/service-link.md).
// The numbers, the error frames, and how a request becomes a chain. An operation is one row; its rights are its own.
#pragma once

#include "chain/node_chains.hpp"
#include "chain/service_chains.hpp"

#include <celeritas/operation.hpp>
#include <celeritas/outgoing.hpp>

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <utility>

namespace excubitor::chain {

inline constexpr std::uint16_t kOwnContractVersion = 1;
inline constexpr std::uint16_t kSecretsResolve = 0x0d01;
/** From another site's Excubitor (operations/site_operations.hpp). */
inline constexpr std::uint16_t kSiteOperationRequest = 0x0d02;
inline constexpr std::uint16_t kSiteGrantRenew = 0x0d03;
/** (operations/site_sources.hpp) */
inline constexpr std::uint16_t kSiteBundleCreate = 0x0d04;
inline constexpr std::uint16_t kSiteFileRead = 0x0d05;
/** (revisor_build/site_builds.hpp) */
inline constexpr std::uint16_t kSiteBuildRequest = 0x0d06;
inline constexpr std::uint16_t kSiteBuildRead = 0x0d07;

/** Only for a service on this machine, whatever its rights: what it answers never leaves the machine. */
[[nodiscard]] constexpr bool only_on_this_machine(std::uint16_t operation) { return operation == kSecretsResolve; }

/** The numbers of an error frame. */
enum class OwnError : std::uint16_t {
    version_unsupported = 0x0d01,
    unauthenticated = 0x0d02,
    invalid_argument = 0x0d03,
    forbidden = 0x0d04,
    busy = 0x0d05,
    unavailable = 0x0d06,
    /** What was asked cannot be done now; the reason is the `code` of the diagnostics. */
    rejected = 0x0d07,
};
const char* to_string(OwnError error);
celeritas::Refusal own_refusal(OwnError error, const std::string& message = {});
/** `reason`: the operation's own word for it, for a program too. */
celeritas::Refusal own_refusal(OwnError error, const std::string& reason, bool retryable);
/** That word in another Excubitor's refusal; empty when there is none. */
std::string reason_of(const celeritas::Refused& refused);

/** The operation, answered on a worker of the connection. */
celeritas::Operation own_operation(std::uint16_t number, std::function<void(celeritas::Request&& request, celeritas::Reply reply)> handle);

/** What a chain begins with, once the caller and `params` were checked. */
struct OwnStart {
    /** The number the ledger keeps, and its version. */
    std::uint16_t operation = 0;
    std::uint16_t contract_version = 1;
    portus::ChainContext context;
    std::string digest;
    ServiceChains::Run run;
};
/** Takes the chain for `caller` and answers, or refuses with the chain's own number (0x04). */
void start_chain(ServiceChains& chains, NodeChains& carriage, const std::string& caller, const celeritas::Reply& reply, OwnStart start);

} // namespace excubitor::chain
