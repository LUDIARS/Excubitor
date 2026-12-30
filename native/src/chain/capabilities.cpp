// Domain: service-chain
#include "chain/capabilities.hpp"

#include "chain/capabilities_text.hpp"

#include <lapilli/crypto.hpp>
#include <portus/cbor.hpp>
#include <portus/chain_unit_id.hpp>

#include <algorithm>

namespace excubitor::chain {
namespace {

using portus::Json;

/** The types of `needs` this declaration uses. */
bool value_allowed(const Json& need, const Json& value) {
    const std::string& type = need.at("type").as_string();
    if (type == "id") return value.is_string() && portus::chain_id_valid(value.as_string());
    if (type == "enum") return value.is_string() && std::ranges::contains(need.at("values").items(), value);
    return false;
}

} // namespace

const Json& capabilities() {
    static const Json kCatalog = Json::parse(kCapabilitiesText);
    return kCatalog;
}

const std::string& capabilities_revision() {
    static const std::string kRevision = cbor_sha256(capabilities());
    return kRevision;
}

const Json* capability(const std::string& subject) {
    const auto& answers = capabilities().at("answers").items();
    const auto found = std::ranges::find_if(answers, [&](const Json& each) { return each.at("subject").as_string() == subject; });
    return found == answers.end() ? nullptr : &*found;
}

bool args_allowed(const Json& answer, const Json& args) {
    const auto& needs = answer.at("needs");
    const auto known = [&](const Json::Member& each) {
        const Json* need = needs.find(each.first);
        return need != nullptr && value_allowed(*need, each.second);
    };
    const auto present = [&](const Json::Member& need) { return !need.second.at("required").as_bool() || args.find(need.first) != nullptr; };
    return args.is_object() && std::ranges::all_of(args.members(), known) && std::ranges::all_of(needs.members(), present);
}

std::string cbor_sha256(const Json& value) {
    const auto encoded = portus::cbor_encode(value);
    return encoded.bytes ? lapilli::crypto::sha256_hex(*encoded.bytes) : std::string();
}

} // namespace excubitor::chain
