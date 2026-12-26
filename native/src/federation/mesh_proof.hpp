// Domain: federation
// The signatures on requests between nodes: HMAC-SHA256 with the shared mesh token
// (src/federation/request-signature.ts) and Ed25519 with the workload's own key (security/proof.ts).
#pragma once

#include <lapilli/http/common.hpp>

#include <string>

namespace excubitor::federation {

inline constexpr const char* kNodeHeader = "x-excubitor-node";
inline constexpr const char* kTimestampHeader = "x-excubitor-ts";
inline constexpr const char* kNonceHeader = "x-excubitor-nonce";
inline constexpr const char* kSignatureHeader = "x-excubitor-signature";
inline constexpr const char* kModeHeader = "x-excubitor-auth";
inline constexpr const char* kSubjectHeader = "x-excubitor-workload";
inline constexpr const char* kAudienceHeader = "x-excubitor-audience";

struct SignedRequest {
    std::string method;
    /** With the query. */
    std::string path;
    long long timestamp = 0;
    std::string nonce;
    std::string body;
};

/** 32 hex digits */
std::string new_nonce();

/** signRequest / verifyRequestSignature (constant time) */
std::string sign_with_token(const std::string& token, const SignedRequest& request);
bool verify_with_token(const std::string& token, const SignedRequest& request, const std::string& signature);

/** The signature over the request, its receiver and the access token it carries (base64url). Throws MeshError. */
std::string sign_proof(const std::string& private_key_pem, const SignedRequest& request, const std::string& audience, const std::string& token);
/** Never throws: a broken key or signature is a refusal. */
bool verify_proof(const std::string& public_key_pem, const SignedRequest& request, const std::string& audience, const std::string& token,
                  const std::string& signature);
bool is_ed25519_public_key(const std::string& pem);
/** The SHA-256 of the key itself (SubjectPublicKeyInfo, DER), as the connections between services name it; empty for no such key. */
std::string public_key_fingerprint(const std::string& pem);

/** signatureHeaders: the shared token's headers. `node` is percent-encoded, since a header takes no Japanese. */
lapilli::http::Headers token_headers(const std::string& token, const std::string& node, const SignedRequest& request);
/** meshProofHeaders */
lapilli::http::Headers proof_headers(const std::string& private_key_pem, const std::string& subject, const std::string& audience,
                                     const std::string& token, const SignedRequest& request);

} // namespace excubitor::federation
