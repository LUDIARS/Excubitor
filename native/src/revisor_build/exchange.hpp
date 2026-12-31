// Domain: federation
// The files of a build (src/revisor-build/files.ts). On the asking side they are in Revisor's exchange folder:
//   requests/<id>.json, outbox/<id>/inputs/...   written by Revisor
//   dispatch/<id>.json                           who got the request; written once, so nothing is sent twice
//   inbox/build-*/                               a result on its way to Revisor's own check
// On the building side each build has a folder of its own: request.json, inputs/..., build.log, result.json.
#pragma once

#include "common/temp_folder.hpp"
#include "revisor_build/build_request.hpp"

#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace excubitor::revisor_build {

/** privateDirectory: a new folder build-* in `root` (absolute). */
std::unique_ptr<TempFolder> private_directory(const std::string& root);

/** readBuildFile: a regular file of at most `limit` bytes. Throws BuildFileMissing or BuildError. */
std::string read_build_file(const std::string& path, std::size_t limit);
/** The same as JSON. */
Json read_build_json(const std::string& path, std::size_t limit);

/** readOutbox: {"request", "digest", "files": [base64, ...]}, every file as the manifest says. Throws. */
Json read_outbox(const std::string& exchange, const BuildRequest& request, const Json& raw, const std::string& digest);

/** decodeBuildBytes: canonical base64 of at most `limit` bytes. Throws BuildError. */
std::string decode_bytes(const std::string& encoded, std::size_t limit);

/** stageBuild: a new folder in `root` with the request and its inputs. Throws. */
std::unique_ptr<TempFolder> stage_build(const std::string& root, const BuildRequest& request, const Json& payload);

struct Receipt {
    std::string peer_id;
    std::string digest;
};
std::optional<Receipt> read_receipt(const std::string& exchange, const std::string& request_id);
/** claimDispatch: false when someone was there before. */
bool claim_dispatch(const std::string& exchange, const std::string& request_id, const Receipt& receipt);

/** readBuildResult: {"result", "log" (base64)}. Throws. */
Json read_build_result(const std::string& directory);

/** A new file for this user only. Throws BuildError when it is there already. */
void write_new_file(const std::string& path, std::string_view bytes);

} // namespace excubitor::revisor_build
