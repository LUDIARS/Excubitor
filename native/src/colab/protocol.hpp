// Domain: compute
// @spec 実行と解放
// What the head office and a site say to each other about a Colab job (src/colab/protocol.ts, receipt.ts, config.ts). Every
// check keeps zod's key order: what is passed on is written the way the Node version writes it.
#pragma once

#include <lapilli/json.hpp>

#include <cstddef>
#include <optional>
#include <string>

namespace excubitor::colab {

using lapilli::Json;

inline constexpr const char* kResultName = "cc-result.json";
inline constexpr std::size_t kMaxResultBytes = 128 * 1024;
inline constexpr std::size_t kMaxArtifactBytes = 16 * 1024 * 1024;
inline constexpr std::size_t kMaxRequestBytes = 4096;

inline constexpr const char* kSubmit = "operation:start";
inline constexpr const char* kStatus = "operation:reflect";
inline constexpr const char* kCancel = "operation:stop";
inline constexpr const char* kCollect = "operation:data-export";
inline constexpr const char* kResource = "service:colab-site-runner";
inline constexpr const char* kMeshJobs = "/api/v1/federation/colab/jobs";

/** What a file may weigh: the report less than an artifact. */
inline std::size_t size_limit(const std::string& name) { return name == kResultName ? kMaxResultBytes : kMaxArtifactBytes; }

/** A request under kMeshJobs: the grant it needs (null: no such route) and the job it names. */
struct MeshRoute {
    const char* action = nullptr;
    std::string id;
};
MeshRoute mesh_route(const std::string& method, const std::string& path);

/** Each: the parsed value, or nullopt. */
bool is_job_id(const std::string& text);
std::optional<Json> parse_submit(const Json& value);
/** {name?} */
std::optional<Json> parse_collect(const Json& value);
/** {name, bytes, sha256} */
std::optional<Json> parse_artifact(const Json& value);
/** {files: [artifact, ...]} */
std::optional<Json> parse_manifest(const Json& value);
/** What a site tells of a job. */
std::optional<Json> parse_receipt(const Json& value);
/** {error: "colab_..."} */
std::optional<Json> parse_peer_error(const Json& value);
/** What the program writes to cc-result.json: {version, attemptId, sourceRevision, exitCode, tests?, metrics?, checkpoints}. */
std::optional<Json> parse_result(const Json& value);

/**
 * EXCUBITOR_COLAB_CONFIG_FILE: {colab?: this site's settings, hq?: {sitePeerId}}. No path: {}. Throws std::runtime_error when the
 * file cannot be read or holds something else.
 */
Json load_settings(const std::optional<std::string>& path);
std::optional<Json> parse_settings(const Json& value);

} // namespace excubitor::colab
