// Domain: federation
// The mesh as a source of updates (src/federation/operations/mesh-source.ts, bundle-server.ts,
// security/artifact.ts): a site that cannot reach GitHub gets a repository's main branch from the site that asked for
// the update, as a git bundle whose SHA-256 this site's administrator approved in the mesh security file.
#pragma once

#include "federation/mesh_client.hpp"
#include "process/exec_capture.hpp"
#include "update/progress.hpp"
#include "update/steps.hpp"

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace excubitor {
class TempFolder;
}

namespace excubitor::operations {

using lapilli::Json;

inline constexpr const char* kMeshRemoteRef = "refs/remotes/mesh/main";

struct MeshSourceDeps {
    /** The bundle of a repository, written to a file. */
    std::function<federation::MeshClient::Download(const federation::RemotePeer& peer, const std::string& repository, const std::string& destination)> download;
    /** requireApprovedBundle: throws when the file is not the approved one. */
    std::function<void(const std::string& repository, const std::string& file)> approve;
    process::ExecCapture exec;
    const update::UpdateSteps* steps = nullptr;
};

/** requireApprovedBundle against the administrator's file. Throws. */
void require_approved_bundle(const env::Reader& env, const std::string& repository, const std::string& file);

/** fastForwardFromMesh: up to the first step that failed. */
std::vector<update::StepResult> fast_forward_from_mesh(const federation::RemotePeer& peer, const std::string& repository, const std::string& repo_dir,
                                                       const std::string& branch, const MeshSourceDeps& deps, update::Progress& progress);

/** meshCloner: an empty `target` becomes a clone of main, with GitHub as its origin. Throws std::runtime_error. */
void clone_from_mesh(const federation::RemotePeer& peer, const std::string& repository, const std::string& target, const std::string& root,
                     const MeshSourceDeps& deps);

/** owner/name */
bool is_repository_name(const std::string& text);
/** A commit id, whole or its first 7 characters or more. */
bool is_commit_hash(const std::string& text);

/** findRepoCheckout: the checkout of the first service of this repository. */
std::optional<std::string> find_repository_checkout(const Json& catalog, const std::string& repository);

/** The commit main is at; nullopt: there is no main. */
std::optional<std::string> main_commit(const std::string& repo_dir, const process::ExecCapture& exec);

struct Bundle {
    /** Unset with status 0: the other side has everything. */
    std::shared_ptr<TempFolder> folder;
    std::string path;
    /** Not 0: the answer's status, with `error`. */
    int status = 0;
    std::string error;
};
/** createMainBundle: main, without what `have` already holds. */
Bundle create_main_bundle(const std::string& repo_dir, const std::optional<std::string>& have, const process::ExecCapture& exec);

} // namespace excubitor::operations
