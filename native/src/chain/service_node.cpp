// Domain: service-chain
#include "chain/service_node.hpp"

#include "chain/own_contract.hpp"
#include "common/json_fields.hpp"

#include <portus/cbor.hpp>
#include <portus/tls_mutual.hpp>

#include <algorithm>
#include <charconv>
#include <stdexcept>
#include <system_error>
#include <utility>

namespace excubitor::chain {
namespace {

constexpr const char* kAuthority = "cernere";

/** The names the chains of HTTPS are kept under (HttpChains): no service may have one of them. */
bool is_taken(const std::string& service) { return service == "browser" || service == "browser-guest" || service.starts_with(kTokenCallerPrefix); }

/** "192.0.2.1:17336" or "[2001:db8::1]:17336" */
std::optional<celeritas::RemoteListener> listener_of(const std::string& text) {
    const auto colon = text.rfind(':');
    if (colon == std::string::npos || colon == 0) return std::nullopt;
    std::string address = text.substr(0, colon);
    if (address.front() == '[' && address.back() == ']') address = address.substr(1, address.size() - 2);
    else if (address.find(':') != std::string::npos) return std::nullopt;
    std::uint16_t port = 0;
    const char* end = text.data() + text.size();
    const auto read = std::from_chars(text.data() + colon + 1, end, port);
    if (read.ec != std::errc() || read.ptr != end || address.empty()) return std::nullopt;
    return celeritas::RemoteListener{.address = std::move(address), .port = port};
}

bool is_fingerprint(const lapilli::Json& value) {
    constexpr std::size_t kHexDigits = 64;
    if (!value.is_string()) return false;
    const auto& text = value.get_ref<const std::string&>();
    return text.size() == kHexDigits && text.find_first_not_of("0123456789abcdef") == std::string::npos;
}

/** "…" or ["…", "…"]; nullopt: neither. The same one twice is one, or ServiceTrust would take no register. */
std::optional<std::vector<std::string>> fingerprints_of(const lapilli::Json& value) {
    constexpr std::size_t kMost = 2;
    const lapilli::Json list = value.is_array() ? value : lapilli::Json::array({value});
    if (list.size() > kMost || !std::ranges::all_of(list, is_fingerprint)) return std::nullopt;
    auto out = list.get<std::vector<std::string>>();
    if (out.size() == kMost && out.front() == out.back()) out.pop_back();
    return out;
}

} // namespace

ServiceLink::Read read_service_link(const std::optional<lapilli::Json>& runtime_config) {
    const auto* json = runtime_config ? fields::member(*runtime_config, "serviceLink") : nullptr;
    if (json == nullptr) return {std::nullopt, "serviceLink is not set"};
    ServiceLink out;
    const std::pair<const char*, std::string*> needed[] = {
        {"privateKey", &out.private_key}, {"clientId", &out.client_id}, {"clientSecret", &out.client_secret}};
    for (const auto& [key, value] : needed) {
        *value = fields::text_or_empty(*json, key);
        if (value->empty()) return {std::nullopt, std::string("serviceLink.") + key + " is missing"};
    }
    const auto* keys = fields::member(*json, "cernereKey");
    if (keys == nullptr || keys->empty() || *keys == "") return {std::nullopt, "serviceLink.cernereKey is missing"};
    auto fingerprints = fingerprints_of(*keys);
    if (!fingerprints) return {std::nullopt, "serviceLink.cernereKey is not one or two SHA-256 in lower-case hex"};
    out.authority_keys = std::move(*fingerprints);
    out.authority_url = fields::text_or_empty(*json, "cernereUrl");
    if (const auto service = fields::text(*json, "service")) out.service = *service;
    if (const auto listen = fields::text(*json, "listen")) {
        out.listen = listener_of(*listen);
        if (!out.listen) return {std::nullopt, "serviceLink.listen is not <ip>:<port>"};
    }
    return {std::move(out), {}};
}

ServiceNode::ServiceNode(ServiceLink link, ServiceNodeNames names, std::function<void(const std::string&)> log)
    : link_(std::move(link)), names_(std::move(names)), log_(std::move(log)), trust_(link_.service, {.service = kAuthority, .keys = link_.authority_keys}) {}

portus::ServiceLinkAnswer ServiceNode::ask(portus::ServiceLinkOperation operation, const std::string& service_auth, const portus::Json& params, std::chrono::milliseconds wait) const {
    auto encoded = portus::cbor_encode(params);
    if (!encoded.bytes) return {std::nullopt, "the request cannot be written"};
    celeritas::Outgoing request;
    request.operation = static_cast<std::uint16_t>(operation);
    request.contract_version = portus::kServiceLinkVersion;
    request.service_auth = service_auth;
    request.params = std::move(*encoded.bytes);
    auto answer = node_->peer({.service = kAuthority, .local_name = names_.authority, .url = link_.authority_url}).call(std::move(request), wait);
    return {std::move(answer.body), answer.refused ? answer.refused->message : answer.reason};
}

void ServiceNode::open(std::vector<celeritas::Operation> operations) {
    celeritas::NodeOptions options;
    options.service = link_.service;
    options.remote = link_.listen;
    options.local_name = names_.own;
    options.identity = {.certificate_pem = portus::tls_self_signed(link_.private_key), .private_key_pem = link_.private_key};
    const auto own_key = portus::tls_key_sha256(options.identity.certificate_pem);
    options.peer_check = [this](const celeritas::PeerKey& key) {
        auto service = trust_.service_for_key(key.sha256);
        return service && is_taken(*service) ? std::nullopt : std::move(service);
    };
    options.verify = [this](const celeritas::Credentials& credentials) -> std::optional<celeritas::Caller> {
        if (credentials.route != celeritas::Route::Local && only_on_this_machine(credentials.operation)) return std::nullopt;
        // No operation here is a user's, and nothing tells when a user's proof ended.
        if (!credentials.subject_auth.empty() || !trust_.accepts({credentials.service_auth, credentials.connected_service, credentials.connected_key})) return std::nullopt;
        return celeritas::Caller{.service = credentials.connected_service, .subject = {}};
    };
    options.operations = std::move(operations);
    options.log = log_;
    auto started = celeritas::Node::start(std::move(options));
    if (!started.node) throw std::runtime_error(std::string(celeritas::to_string(started.error)) + ": " + started.detail);
    node_ = std::move(started.node);

    portus::ServiceSessionOptions session;
    session.client_id = link_.client_id;
    session.client_secret = link_.client_secret;
    session.key_sha256 = own_key.value_or("");
    session.call = [this](portus::ServiceLinkOperation operation, const std::string& service_auth, const portus::Json& params, std::chrono::milliseconds wait) { return ask(operation, service_auth, params, wait); };
    // A caller whose key was taken back does not stay connected.
    session.changed = [this] { node_->recheck_peers(); };
    session.log = log_;
    session_ = std::make_unique<portus::ServiceSession>(trust_, std::move(session));
    session_->start();
    opened_ = true;
}

celeritas::Answer ServiceNode::call(const celeritas::PeerAddress& address, std::uint16_t operation, std::uint16_t contract_version, const portus::Json& params,
                                    std::chrono::milliseconds wait) const {
    const auto fail = [](const char* reason) {
        celeritas::Answer answer;
        answer.reason = reason;
        return answer;
    };
    if (!is_open()) return fail("the connection between services is not set up here");
    auto encoded = portus::cbor_encode(params);
    if (!encoded.bytes) return fail("the request cannot be written");
    celeritas::Outgoing request;
    request.operation = operation;
    request.contract_version = contract_version;
    request.service_auth = credential(address.service);
    if (request.service_auth.empty()) return fail("Cernere gives no credential for this service");
    request.params = std::move(*encoded.bytes);
    return node_->peer(address).call(std::move(request), wait);
}

std::shared_ptr<celeritas::ChainClient> ServiceNode::chains_at(const celeritas::PeerAddress& address) {
    std::lock_guard lock(clients_mutex_);
    if (!is_open()) return nullptr;
    auto& client = clients_[{address.service, address.url}];
    if (!client) client = std::make_shared<celeritas::ChainClient>(node_->peer(address));
    return client;
}

void ServiceNode::stop() {
    std::map<std::pair<std::string, std::string>, std::shared_ptr<celeritas::ChainClient>> clients;
    {
        std::lock_guard lock(clients_mutex_);
        opened_ = false;
        clients.swap(clients_);
    }
    for (const auto& [address, client] : clients) client->stop();
    // The node first, so that a request of the session does not wait for its answer.
    if (node_) node_->stop();
    if (session_) session_->stop();
}

} // namespace excubitor::chain
