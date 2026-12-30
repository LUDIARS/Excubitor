// Domain: test-environment
// Cernere's side of the connection between services (Cernere spec/interface/service-link.md) for a test: who has which key,
// who may call whom, the register each service is told, and the credentials for a call. Everything is kept in memory.
#pragma once

#include "support/throwaway_identity.hpp"

#include <celeritas/node.hpp>
#include <lapilli/crypto.hpp>
#include <portus/cbor.hpp>
#include <portus/crypto.hpp>
#include <portus/json.hpp>
#include <portus/service_session.hpp>
#include <portus/util.hpp>

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace excubitor::test {

/** Thread-safety: thread-safe. */
class FakeAuthority {
public:
    /** One registration. */
    struct Member {
        /** The SHA-256 of its public key. */
        std::string key;
        std::set<std::string> may_call;
        std::vector<std::string> scopes;
        int generation = 1;
    };
    using Members = std::map<std::string, Member>;

    FakeAuthority(celeritas::Identity identity, std::string local_name, Members members) : key_(celeritas::public_key_sha256(identity.certificate_pem).value()), members_(std::move(members)) {
        celeritas::NodeOptions options;
        options.service = "cernere";
        options.local_name = std::move(local_name);
        options.identity = std::move(identity);
        options.peer_check = [this](const celeritas::PeerKey& key) -> std::optional<std::string> {
            const std::lock_guard lock(mutex_);
            for (const auto& [name, member] : members_) {
                if (member.key == key.sha256) return name;
            }
            return std::nullopt;
        };
        options.verify = [this](const celeritas::Credentials& credentials) -> std::optional<celeritas::Caller> {
            const std::lock_guard lock(mutex_);
            const bool opens = credentials.operation == static_cast<std::uint16_t>(portus::ServiceLinkOperation::open_session);
            const bool good = opens ? credentials.service_auth == client_id(credentials.connected_service) + ":" + client_secret(credentials.connected_service) : issued_.contains({credentials.connected_service, credentials.service_auth});
            return good ? std::optional(celeritas::Caller{.service = credentials.connected_service, .subject = {}}) : std::nullopt;
        };
        const auto add = [&](portus::ServiceLinkOperation number, std::function<portus::Json(const celeritas::Request&)> answer) {
            celeritas::Operation operation;
            operation.number = static_cast<std::uint16_t>(number);
            operation.contract_versions = {portus::kServiceLinkVersion};
            operation.errors = {.version_unsupported = 0x0501, .unauthenticated = 0x0502, .busy = 0x0506, .unavailable = 0x0507};
            operation.handle = [answer = std::move(answer)](celeritas::Request&& request, const celeritas::Reply& reply) {
                const auto body = answer(request);
                if (body.is_null()) (void)reply.refuse({.code = 0x0504, .retryable = false, .message = "SESSION_FORBIDDEN", .diagnostics = {}});
                else (void)reply.finish(portus::cbor_encode(body).bytes.value());
            };
            options.operations.push_back(std::move(operation));
        };
        add(portus::ServiceLinkOperation::open_session, [this](const auto& request) { return open(request); });
        add(portus::ServiceLinkOperation::issue_service_auth, [this](const auto& request) { return issue(request); });
        add(portus::ServiceLinkOperation::wait_register, [this](const auto& request) { return wait(request); });
        auto started = celeritas::Node::start(std::move(options));
        if (!started.node) throw std::runtime_error("the authority of the test cannot start: " + started.detail);
        node_ = std::move(started.node);
    }
    ~FakeAuthority() {
        {
            const std::lock_guard lock(mutex_);
            stopping_ = true;
        }
        changed_.notify_all();
        node_->stop();
    }
    FakeAuthority(const FakeAuthority&) = delete;
    FakeAuthority& operator=(const FakeAuthority&) = delete;

    static std::string client_id(const std::string& service) { return "client-" + service; }
    static std::string client_secret(const std::string& service) { return "secret-for-a-test-" + service; }
    [[nodiscard]] const std::string& key() const { return key_; }
    /** The register's version that holds now. */
    [[nodiscard]] std::string revision() const {
        const std::lock_guard lock(mutex_);
        return "r" + std::to_string(revision_);
    }
    /** Changes what is registered; who waits is told at once. */
    void change(const std::function<void(Members&)>& work) {
        {
            const std::lock_guard lock(mutex_);
            work(members_);
            ++revision_;
        }
        changed_.notify_all();
    }
    std::string signing_public_key() const {
        std::string raw(32, '\0');
        std::size_t size = raw.size();
        (void)EVP_PKEY_get_raw_public_key(signer_.get(), reinterpret_cast<unsigned char*>(raw.data()), &size);
        return portus::base64_encode(raw);
    }
    /** The credential `from` shows to `to`. `change`: makes it another one before it is signed. */
    [[nodiscard]] std::string credential(const std::string& from, const std::string& to, const std::function<void(portus::Json& claims)>& change = {}) const {
        const std::lock_guard lock(mutex_);
        return sign(from, to, change);
    }

private:
    using Json = portus::Json;
    static constexpr std::int64_t kLastsMs = 900'000;
    static constexpr std::chrono::seconds kHold{10};

    [[nodiscard]] std::string sign(const std::string& from, const std::string& to, const std::function<void(Json& claims)>& change) const {
        const auto found = members_.find(from);
        const Member member = found == members_.end() ? Member{} : found->second;
        const auto now = portus::now_ms();
        Json claims = Json::object({{"kind", "service"}, {"sub", from}, {"aud", to}, {"cnf", Json::object({{"spki", member.key}})}, {"gen", member.generation},
                                    {"iat", portus::iso_time(now)}, {"exp", portus::iso_time(now + kLastsMs)}, {"jti", lapilli::crypto::random_hex(8)}});
        if (change) change(claims);
        // PASETO v4.public: Ed25519 over the pieces, each behind its length.
        const std::string message = claims.dump();
        std::string signed_text;
        const auto number = [&signed_text](std::uint64_t value) {
            for (int i = 0; i < 8; ++i) signed_text += static_cast<char>((value >> (8 * i)) & 0xff);
        };
        number(4);
        for (const std::string& piece : {std::string("v4.public."), message, std::string(), std::string()}) {
            number(piece.size());
            signed_text += piece;
        }
        std::string signature(64, '\0');
        std::size_t size = signature.size();
        const std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> context(EVP_MD_CTX_new(), EVP_MD_CTX_free);
        if (EVP_DigestSignInit(context.get(), nullptr, nullptr, nullptr, signer_.get()) != 1 ||
            EVP_DigestSign(context.get(), reinterpret_cast<unsigned char*>(signature.data()), &size, reinterpret_cast<const unsigned char*>(signed_text.data()), signed_text.size()) != 1)
            throw std::runtime_error("the credential of the test cannot be signed");
        return "v4.public." + portus::base64url_encode(message + signature);
    }
    /** What `service` is told. The lock is held. */
    [[nodiscard]] Json register_for(const std::string& service) const {
        Json peers = Json::array();
        for (const auto& [name, member] : members_) {
            const bool inbound = member.may_call.contains(service);
            const bool outbound = members_.at(service).may_call.contains(name);
            if (name == service || (!inbound && !outbound)) continue;
            Json scopes = Json::array();
            for (const auto& scope : member.scopes) scopes.push_back(scope);
            peers.push_back(Json::object({{"service", name}, {"keys", Json::array({member.key})}, {"generation", member.generation}, {"inbound", inbound}, {"outbound", outbound}, {"scopes", scopes}}));
        }
        std::string raw(32, '\0');
        std::size_t size = raw.size();
        (void)EVP_PKEY_get_raw_public_key(signer_.get(), reinterpret_cast<unsigned char*>(raw.data()), &size);
        return Json::object({{"revision", "r" + std::to_string(revision_)}, {"signingKeys", Json::array({Json::object({{"kid", "test"}, {"publicKey", portus::base64_encode(raw)}})})}, {"peers", peers}});
    }
    Json open(const celeritas::Request& request) {
        const std::lock_guard lock(mutex_);
        const auto token = sign(request.caller.service, "cernere", {});
        issued_.insert({request.caller.service, token});
        return Json::object({{"session", "s-" + request.caller.service}, {"token", token}, {"expiresInMs", kLastsMs}, {"register", register_for(request.caller.service)}});
    }
    Json issue(const celeritas::Request& request) {
        const std::lock_guard lock(mutex_);
        const std::string& to = request.params.at("audience").as_string();
        if (to != "cernere" && !members_.at(request.caller.service).may_call.contains(to)) return {};
        const auto token = sign(request.caller.service, to, {});
        if (to == "cernere") issued_.insert({request.caller.service, token});
        return Json::object({{"token", token}, {"expiresInMs", kLastsMs}});
    }
    Json wait(const celeritas::Request& request) {
        std::unique_lock lock(mutex_);
        const std::string& seen = request.params.at("revision").as_string();
        const auto moved = [&] { return stopping_ || seen != "r" + std::to_string(revision_); };
        if (!changed_.wait_for(lock, kHold, moved) || stopping_) return Json::object();
        return Json::object({{"register", register_for(request.caller.service)}});
    }

    const std::string key_;
    const KeyHandle signer_ = throwaway_key();
    mutable std::mutex mutex_;
    std::condition_variable changed_;
    Members members_;
    int revision_ = 1;
    bool stopping_ = false;
    std::set<std::pair<std::string, std::string>> issued_;
    std::unique_ptr<celeritas::Node> node_;
};

} // namespace excubitor::test
