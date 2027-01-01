// Domain: service-chain
#include "chain/own_contract.hpp"

#include <portus/cbor.hpp>

#include <algorithm>
#include <stdexcept>

namespace excubitor::chain {

const char* to_string(OwnError error) {
    switch (error) {
    case OwnError::version_unsupported: return "EXCUBITOR_VERSION_UNSUPPORTED";
    case OwnError::unauthenticated: return "EXCUBITOR_UNAUTHENTICATED";
    case OwnError::invalid_argument: return "EXCUBITOR_INVALID_ARGUMENT";
    case OwnError::forbidden: return "EXCUBITOR_FORBIDDEN";
    case OwnError::busy: return "EXCUBITOR_BUSY";
    case OwnError::unavailable: return "EXCUBITOR_UNAVAILABLE";
    case OwnError::rejected: return "EXCUBITOR_REJECTED";
    }
    return "EXCUBITOR_UNAVAILABLE";
}

celeritas::Refusal own_refusal(OwnError error, const std::string& message) {
    return {.code = static_cast<std::uint16_t>(error),
            .retryable = error == OwnError::busy || error == OwnError::unavailable,
            .message = message.empty() ? to_string(error) : message,
            .diagnostics = {}};
}

celeritas::Refusal own_refusal(OwnError error, const std::string& reason, bool retryable) {
    const auto diagnostics = portus::cbor_encode(portus::Json::array({portus::Json::object({{"code", reason}})}));
    return {.code = static_cast<std::uint16_t>(error), .retryable = retryable, .message = reason, .diagnostics = diagnostics.bytes.value_or("")};
}

std::string reason_of(const celeritas::Refused& refused) {
    if (!refused.diagnostics.is_array() || refused.diagnostics.items().empty()) return {};
    const auto* code = refused.diagnostics.items().front().find("code");
    return code != nullptr && code->is_string() ? code->as_string() : std::string();
}

celeritas::Operation own_operation(std::uint16_t number, std::function<void(celeritas::Request&&, celeritas::Reply)> handle) {
    const auto code = [](OwnError error) { return static_cast<std::uint16_t>(error); };
    return {.number = number,
            .contract_versions = {kOwnContractVersion},
            .errors = {code(OwnError::version_unsupported), code(OwnError::unauthenticated), code(OwnError::busy), code(OwnError::unavailable)},
            .handle = std::move(handle)};
}

bool only(const portus::Json& params, std::initializer_list<std::string_view> names, const celeritas::Reply& reply) {
    const auto& given = params.members();
    const auto other = std::ranges::find_if(given, [&](const auto& member) { return std::ranges::find(names, member.first) == names.end(); });
    if (other == given.end()) return true;
    (void)reply.refuse(own_refusal(OwnError::invalid_argument, other->first + " is not a part of this request"));
    return false;
}

std::optional<portus::ChainContext> context_of(const portus::Json& params, const celeritas::Reply& reply) {
    const auto* ctx = params.find("ctx");
    auto context = portus::parse_chain_context(ctx != nullptr ? *ctx : portus::Json());
    if (!context.value) (void)reply.refuse(own_refusal(OwnError::invalid_argument, context.problem));
    return std::move(context.value);
}

std::string text_in(const portus::Json& params, const char* name) {
    const auto* value = params.find(name);
    return value != nullptr && value->is_string() ? value->as_string() : std::string();
}

void finish(const celeritas::Reply& reply, const portus::Json& body) {
    auto encoded = portus::cbor_encode(body);
    if (!encoded.bytes) throw std::runtime_error("an answer that CBOR cannot carry");
    (void)reply.finish(std::move(*encoded.bytes));
}

void start_chain(ServiceChains& chains, NodeChains& carriage, const std::string& caller, const celeritas::Reply& reply, OwnStart start) {
    const portus::ChainKey key{caller, start.context.chain, start.context.call};
    carriage.ask(key, reply, std::nullopt, [&](const portus::ChainDestination& to) -> std::optional<celeritas::Refusal> {
        const auto admission = chains.accept({caller, ""}, start.operation, start.contract_version, start.context, start.digest, to, start.run);
        return admission.kind == portus::ChainAdmission::Kind::refused ? std::optional(chain_refusal_frame(admission.error)) : std::nullopt;
    });
}

} // namespace excubitor::chain
