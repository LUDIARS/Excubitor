// Domain: test-environment
#pragma once
#include "federation/cc_launch.hpp"
#include "db/excubitor_schema.hpp"
#include <lapilli/crypto.hpp>
#include <openssl/evp.h>
#include <memory>

namespace excubitor::test {
namespace cc = federation::cc_launch;

// This fixture substitutes only for the authenticated Cr lookup and local policy.
// It signs the existing cr-v1 proof with a fresh, in-memory key, never an installed key.
struct SyntheticCc {
    std::unique_ptr<EVP_PKEY,decltype(&EVP_PKEY_free)> key{EVP_PKEY_Q_keygen(nullptr,nullptr,"ED25519"),EVP_PKEY_free};
    const std::string credential=lapilli::crypto::random_hex(20);
    cc::Permit p;
    cc::Request r;
    SyntheticCc(std::string action="start") {
        using namespace std::chrono;
        const auto now=duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
        r.https=true;
        r.method="POST";
        r.path="/api/v1/federation/operations";
        r.mode="cr-v1";
        r.subject=p.subject=p.configured_cc="fixture/cc";
        r.audience=p.audience=p.local_ex="fixture/ex";
        r.timestamp_ms=now;
        r.nonce=lapilli::crypto::random_hex(16);
        r.body=R"({"target":{"kind":"service","code":"demo"},"action":")"+action+"\"}";
        p.action="operation:"+action;
        p.resource="service:demo";
        p.issued_ms=now-1000;
        p.expires_ms=now+50000;
        p.registered_peer=p.native_target_enabled=p.covered=p.preflight_ok=true;
        std::size_t n=p.confirmation_key.size();
        if (!key || EVP_PKEY_get_raw_public_key(key.get(),p.confirmation_key.data(),&n)!=1 ||
            n!=p.confirmation_key.size()) throw std::runtime_error("fixture key");
        sign();
    }
    void sign() {
        const std::string message=R"(["excubitor-cr-v1","POST","/api/v1/federation/operations",)"+
            std::to_string(r.timestamp_ms)+",\""+r.nonce+"\",\""+lapilli::crypto::sha256_hex(r.body)+
            "\",\""+r.audience+"\",\""+lapilli::crypto::sha256_hex(credential)+"\"]";
        std::unique_ptr<EVP_MD_CTX,decltype(&EVP_MD_CTX_free)> ctx(EVP_MD_CTX_new(),EVP_MD_CTX_free);
        auto len=r.proof.size();
        if (!ctx || EVP_DigestSignInit(ctx.get(),nullptr,nullptr,nullptr,key.get())!=1 ||
            EVP_DigestSign(ctx.get(),r.proof.data(),&len,
                reinterpret_cast<const unsigned char*>(message.data()),message.size())!=1 ||
            len!=r.proof.size()) throw std::runtime_error("fixture signature");
    }
    cc::Resolve authority() const {
        return [this](std::string_view value,const std::string& code,const std::string& action)
            ->std::optional<cc::Permit> {
            if (value!=credential || code!="demo" || (action!="start" && action!="restart")) return {};
            return p;
        };
    }
    cc::Result send(db::Database& owner,const local_control::ClientOptions& ipc) const {
        return cc::dispatch(owner,ipc,authority(),r,credential);
    }
};
}
