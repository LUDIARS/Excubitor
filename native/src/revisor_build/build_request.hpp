// Domain: federation
// A build Revisor wants done on another operating system (src/revisor-build/protocol.ts, dispatch-policy.ts, and what
// Node loaded from Revisor's own src/cloud-build/: canonical.mjs, input-policy.mjs, environment.mjs). The request is
// Revisor's file "revisor.cloud-build.request/1"; its digest is taken over the canonical JSON, so both sides
// know they speak of the same one.
#pragma once

#include <lapilli/json.hpp>

#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace excubitor::revisor_build {

using lapilli::Json;

inline constexpr const char* kBuildPath = "/api/v1/federation/operations/revisor-build";
inline constexpr std::size_t kMaxInputBytes = 64u * 1024 * 1024;
inline constexpr std::size_t kMaxLogBytes = 16u * 1024 * 1024;
inline constexpr std::size_t kMaxRequestBytes = 8u * 1024 * 1024;
/** As base64, with what is around it. */
inline constexpr std::size_t kMaxBodyBytes = (kMaxInputBytes + 2) / 3 * 4 + 1024 * 1024;
inline constexpr std::size_t kMaxResultBodyBytes = (kMaxLogBytes + 2) / 3 * 4 + 512 * 1024;

/** what() is a code, like "build_input_mismatch". */
class BuildError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};
/** A file or a document that does not have the agreed shape. */
class BuildShapeError : public BuildError {
public:
    using BuildError::BuildError;
};
/** A file that is not there. */
class BuildFileMissing : public BuildError {
public:
    using BuildError::BuildError;
};

struct BuildInput {
    std::string path;
    std::size_t size = 0;
    std::string sha256;
};

struct BuildRequest {
    std::string id;
    std::string repository;
    std::string head_sha;
    std::string shard_id;
    std::string nonce;
    std::vector<std::string> tests;
    /** {"os", "arch", "toolchain": {"name", "version"}, "cmake"?} */
    Json environment;
    std::vector<BuildInput> inputs;
    long long issued_at = 0;
    long long expires_at = 0;
};

/** /^[A-Za-z0-9_-][A-Za-z0-9._-]{0,119}$/ */
bool is_request_id(const std::string& text);
/** BuildRequest.parse. Throws BuildShapeError. */
BuildRequest parse_build_request(const Json& document);
/** The environment part alone (a site's own file has one too). Throws BuildShapeError. */
Json parse_build_environment(const Json& value);

/** digestOf */
std::string digest_of(const Json& document);
/** canonicalJson: keys in order, no spaces. */
std::string canonical_json(const Json& value);

/** The path Revisor would send, or a throw: outside the repository, or named like a secret or a database. */
std::string normalize_input_path(const std::string& path);
/** validateManifest: every path as Revisor sends it, good on every system, once; 64 MiB together. Throws BuildError. */
void check_manifest(const BuildRequest& request);
/** environmentMismatches(...).length === 0 */
bool environment_fits(const Json& required, const Json& actual);

/** The operation's id: the same request is the same operation. */
std::string operation_id_of(const std::string& request_id);
/** bindBuildResult: the result is this very request's. */
bool belongs_to(const Json& result, const BuildRequest& request, const std::string& digest);

/** planBuildDispatch without a receipt: why nothing is sent, or nullopt. */
std::optional<std::string> refusal_to_send(const BuildRequest& request, long long now_ms, bool has_peer);

} // namespace excubitor::revisor_build
