// Domain: federation
#include "federation/mesh_proof.hpp"

#include "federation/mesh_policy.hpp"

#include <lapilli/crypto.hpp>
#include <lapilli/json.hpp>
#include <lapilli/text.hpp>
#include <lapilli/url.hpp>

#include <openssl/bio.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/x509.h>

#include <memory>
#include <utility>

namespace excubitor::federation {
namespace {

struct Free {
    void operator()(BIO* value) const { BIO_free(value); }
    void operator()(EVP_PKEY* value) const { EVP_PKEY_free(value); }
    void operator()(EVP_MD_CTX* value) const { EVP_MD_CTX_free(value); }
};
using Bio = std::unique_ptr<BIO, Free>;
using Key = std::unique_ptr<EVP_PKEY, Free>;
using Digest = std::unique_ptr<EVP_MD_CTX, Free>;

constexpr std::size_t kSignatureBytes = 64;

/** Null for anything but an Ed25519 key. */
Key read_key(const std::string& pem, bool is_private) {
    if (!std::in_range<int>(pem.size())) return Key();
    const Bio bio(BIO_new_mem_buf(pem.data(), static_cast<int>(pem.size())));
    // No password callback: an encrypted key is refused instead of asking on the console.
    const auto no_password = [](char*, int, int, void*) { return 0; };
    Key key(!bio ? nullptr
            : is_private ? PEM_read_bio_PrivateKey(bio.get(), nullptr, no_password, nullptr)
                         : PEM_read_bio_PUBKEY(bio.get(), nullptr, no_password, nullptr));
    ERR_clear_error();
    if (key && EVP_PKEY_get_base_id(key.get()) != EVP_PKEY_ED25519) key.reset();
    return key;
}

std::string canonical_request(const SignedRequest& request) {
    return lapilli::text::ascii_upper(request.method) + "\n" + request.path + "\n" + std::to_string(request.timestamp) + "\n" + request.nonce + "\n" +
           lapilli::crypto::sha256_hex(request.body);
}

std::string canonical_proof(const SignedRequest& request, const std::string& audience, const std::string& token) {
    return lapilli::json::stringify(lapilli::Json::array({"excubitor-cr-v1", lapilli::text::ascii_upper(request.method), request.path, request.timestamp,
                                                          request.nonce, lapilli::crypto::sha256_hex(request.body), audience,
                                                          lapilli::crypto::sha256_hex(token)}));
}

// NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): OpenSSL takes bytes as unsigned char* (§C2.5)
const unsigned char* bytes(const std::string& text) { return reinterpret_cast<const unsigned char*>(text.data()); }

} // namespace

std::string new_nonce() { return lapilli::crypto::random_hex(16); }

std::string sign_with_token(const std::string& token, const SignedRequest& request) {
    return lapilli::crypto::to_hex(lapilli::crypto::hmac_sha256(token, canonical_request(request)));
}

bool verify_with_token(const std::string& token, const SignedRequest& request, const std::string& signature) {
    return lapilli::crypto::constant_time_equal(sign_with_token(token, request), lapilli::text::ascii_lower(signature));
}

std::string sign_proof(const std::string& private_key_pem, const SignedRequest& request, const std::string& audience, const std::string& token) {
    const Key key = read_key(private_key_pem, true);
    if (!key) throw MeshError("mesh_ed25519_key_required");
    const Digest digest(EVP_MD_CTX_new());
    const std::string text = canonical_proof(request, audience, token);
    std::string signature(kSignatureBytes, '\0');
    std::size_t length = signature.size();
    const bool ok = digest && EVP_DigestSignInit(digest.get(), nullptr, nullptr, nullptr, key.get()) == 1 &&
                    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): OpenSSL takes bytes as unsigned char* (§C2.5)
                    EVP_DigestSign(digest.get(), reinterpret_cast<unsigned char*>(signature.data()), &length, bytes(text), text.size()) == 1;
    ERR_clear_error();
    if (!ok || length != kSignatureBytes) throw MeshError("mesh_proof_failed");
    return lapilli::crypto::base64url_encode(signature);
}

bool verify_proof(const std::string& public_key_pem, const SignedRequest& request, const std::string& audience, const std::string& token,
                  const std::string& signature) {
    const auto raw = lapilli::crypto::base64url_decode(signature);
    if (!raw || raw->size() != kSignatureBytes) return false;
    const Key key = read_key(public_key_pem, false);
    const Digest digest(EVP_MD_CTX_new());
    if (!key || !digest) return false;
    const std::string text = canonical_proof(request, audience, token);
    const bool ok = EVP_DigestVerifyInit(digest.get(), nullptr, nullptr, nullptr, key.get()) == 1 &&
                    EVP_DigestVerify(digest.get(), bytes(*raw), raw->size(), bytes(text), text.size()) == 1;
    ERR_clear_error();
    return ok;
}

bool is_ed25519_public_key(const std::string& pem) { return read_key(pem, false) != nullptr; }

std::string public_key_fingerprint(const std::string& pem) {
    const Key key = read_key(pem, false);
    unsigned char* der = nullptr;
    const int length = key ? i2d_PUBKEY(key.get(), &der) : 0;
    if (length <= 0) return {};
    const std::string text(der, der + length);
    OPENSSL_free(der);
    return lapilli::crypto::sha256_hex(text);
}

lapilli::http::Headers token_headers(const std::string& token, const std::string& node, const SignedRequest& request) {
    return {{kNodeHeader, lapilli::url::encode_uri_component(node)},
            {kTimestampHeader, std::to_string(request.timestamp)},
            {kNonceHeader, request.nonce},
            {kSignatureHeader, sign_with_token(token, request)}};
}

lapilli::http::Headers proof_headers(const std::string& private_key_pem, const std::string& subject, const std::string& audience,
                                     const std::string& token, const SignedRequest& request) {
    return {{"authorization", "Bearer " + token},
            {kModeHeader, "cr-v1"},
            {kSubjectHeader, subject},
            {kAudienceHeader, audience},
            {kTimestampHeader, std::to_string(request.timestamp)},
            {kNonceHeader, request.nonce},
            {kSignatureHeader, sign_proof(private_key_pem, request, audience, token)}};
}

} // namespace excubitor::federation
