// Domain: update
// The GitHub release of each new version (src/update/package-audit/release-notes.ts), shortened for the report.
#pragma once

#include "update/package_audit/npm.hpp"

#include <lapilli/http/client.hpp>

#include <functional>

namespace excubitor::package_audit {

using Fetch = std::function<lapilli::http::ClientResponse(const lapilli::http::ClientRequest&)>;

struct ReleaseNoteOptions {
    std::string cwd;
    std::size_t max_packages = 40;
    /** GITHUB_TOKEN, "" without one. */
    std::string github_token;
    Fetch fetch;
};

/** Fills releaseNotes and releaseUrl of `updates`; gives back the issues. Four packages at a time. */
Json add_release_notes(Json& updates, const Npm& npm, const ReleaseNoteOptions& options);

/** "owner/repo" of a package.json `repository`; nullopt when it is not on GitHub. */
std::optional<std::string> github_repository(const Json& repository);
/** A release as one line of 420 characters at most; nullopt when it says nothing. */
std::optional<std::string> summarize_release(const Json& release);

} // namespace excubitor::package_audit
