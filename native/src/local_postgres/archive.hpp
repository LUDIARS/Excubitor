// Domain: local-postgres
// The pinned downloads of the databases this PC runs itself (src/local-postgres/release.ts, install.ts, archive.ts and
// src/garnet-app/release.ts, install.ts). Changing one means changing version, asset, url and sha256 together, after measuring the
// digest again (spec/feature/local-postgres.md, garnet-app.md).
#pragma once

#include <functional>
#include <string>
#include <vector>

namespace excubitor::local_postgres {

struct PinnedArchive {
    /** Names the staging folder and, for Garnet and .NET, the folder under <root>\bin. */
    std::string id;
    std::string version;
    std::string asset;
    std::string url;
    std::string sha256;
    /** What is taken out of the zip. */
    std::vector<std::string> entries;
    /** What has to be there afterwards. */
    std::vector<std::string> required;
    /** Written after a checked installation; with it there, installing again does nothing. */
    std::string marker;
};

/** PostgreSQL 18 for Windows x64 (EDB's zip): the server and client tools only. */
const PinnedArchive& postgres_release();
/** Garnet 2.2.x for Windows x64. */
const PinnedArchive& garnet_release();
/** The .NET 10 runtime Garnet runs on; nothing is installed for the whole machine. */
const PinnedArchive& dotnet_release();

/** Of this version and digest, with all it needs. */
bool is_installed(const std::string& dir, const PinnedArchive& archive);

struct InstallDeps {
    std::function<void(const std::string& url, const std::string& file)> download;
    std::function<void(const std::string& archive, const std::string& dir, const std::vector<std::string>& entries)> extract;
};
/** Follows redirects; the file is not trusted until its digest was checked. */
InstallDeps default_install_deps();

/**
 * Installs the archive into `dir`; false when it was there already. Nothing is taken out before the digest is the pinned one,
 * and all of it happens in a folder beside `dir`, so a failed download leaves nothing half done. Throws.
 */
bool ensure_installed(const std::string& dir, const PinnedArchive& archive, const InstallDeps& deps = default_install_deps());

} // namespace excubitor::local_postgres
