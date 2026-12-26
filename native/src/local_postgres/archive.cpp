// Domain: local-postgres
#include "local_postgres/archive.hpp"

#include "common/file_digest.hpp"
#include "common/json_fields.hpp"
#include "common/node_path.hpp"
#include "common/temp_folder.hpp"
#include "process/process_log.hpp"
#include "secret_launcher/private_dir.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/http/client.hpp>
#include <lapilli/json.hpp>
#include <lapilli/process.hpp>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <stdexcept>

namespace excubitor::local_postgres {
namespace {

using lapilli::Json;
namespace stdfs = std::filesystem;

bool has_required(const std::string& dir, const PinnedArchive& archive) {
    return std::all_of(archive.required.begin(), archive.required.end(), [&dir](const std::string& file) {
        std::error_code error;
        return stdfs::exists(lapilli::fs::from_utf8(node_path::join(dir, file)), error);
    });
}

void download_file(const std::string& url, const std::string& file) {
    std::ofstream out(lapilli::fs::from_utf8(file), std::ios::binary | std::ios::trunc);
    lapilli::http::ClientRequest request;
    request.url = url;
    request.redirect = lapilli::http::RedirectMode::follow;
    request.timeout = std::chrono::hours(1);
    request.max_body = lapilli::unlimited;
    request.user_agent = "excubitor";
    request.on_chunk = [&out](std::string_view chunk) {
        out.write(chunk.data(), static_cast<std::streamsize>(chunk.size()));
        if (!out) throw std::runtime_error("the download could not be written");
        return true;
    };
    const auto response = lapilli::http::fetch(request);
    if (!response.ok()) throw std::runtime_error("download failed: HTTP " + std::to_string(response.status));
    out.close();
    if (!out) throw std::runtime_error("the download could not be written");
}

/** With the bsdtar of Windows, named by its path: a GNU tar earlier on PATH cannot read a zip. */
void extract_zip(const std::string& archive, const std::string& dir, const std::vector<std::string>& entries) {
    lapilli::process::Spec spec;
#ifdef _WIN32
    spec.argv = {secret_launcher::system32("tar.exe")};
#else
    spec.argv = {"tar"};
#endif
    for (const char* argument : {"-xf", archive.c_str(), "-C", dir.c_str()}) spec.argv.emplace_back(argument);
    spec.argv.insert(spec.argv.end(), entries.begin(), entries.end());
    spec.timeout = std::chrono::minutes(30);
    if (!lapilli::process::run(spec).ok()) throw std::runtime_error("the archive could not be extracted");
}

} // namespace

const PinnedArchive& postgres_release() {
    static const PinnedArchive kRelease{
        "18.7-2", "18.7-2", "postgresql-18.7-2-windows-x64-binaries.zip",
        "https://get.enterprisedb.com/postgresql/postgresql-18.7-2-windows-x64-binaries.zip",
        "74f3740a2e7844118857f297c2067d226f8f2b0652de96022ce54bb27cd60a79",
        // Not pgAdmin, StackBuilder, the manual and the headers.
        {"pgsql/bin", "pgsql/lib", "pgsql/share", "pgsql/server_license.txt", "pgsql/commandlinetools_3rd_party_licenses.txt"},
        {"pgsql/bin/postgres.exe", "pgsql/bin/initdb.exe", "pgsql/bin/pg_ctl.exe", "pgsql/bin/psql.exe", "pgsql/bin/pg_dump.exe"},
        ".postgres-install.json"};
    return kRelease;
}

const PinnedArchive& garnet_release() {
    static const PinnedArchive kRelease{
        "garnet-2.2.14", "2.2.14", "win-x64-based-readytorun.zip",
        "https://github.com/microsoft/garnet/releases/download/v2.2.14/win-x64-based-readytorun.zip",
        "8d7a99ab34fce4ecdb6c63b54db03407fd442ac083514c752fe98328897e384a",
        {"net10.0"}, {"net10.0/GarnetServer.exe"}, ".garnet-app-install.json"};
    return kRelease;
}

const PinnedArchive& dotnet_release() {
    static const PinnedArchive kRelease{
        "dotnet-runtime-10.0.15", "10.0.15", "dotnet-runtime-10.0.15-win-x64.zip",
        "https://builds.dotnet.microsoft.com/dotnet/Runtime/10.0.15/dotnet-runtime-10.0.15-win-x64.zip",
        "c9f219ad2ec570478f4b1950ae56f88a48e76cabba75e7f54764a1d8a9009e87",
        {"dotnet.exe", "host", "shared", "LICENSE.txt", "ThirdPartyNotices.txt"},
        {"dotnet.exe", "host/fxr/10.0.15/hostfxr.dll", "shared/Microsoft.NETCore.App/10.0.15/coreclr.dll"},
        ".garnet-app-install.json"};
    return kRelease;
}

InstallDeps default_install_deps() { return {download_file, extract_zip}; }

bool is_installed(const std::string& dir, const PinnedArchive& archive) {
    try {
        const auto marker = lapilli::json::try_parse(lapilli::fs::read_file_or_throw(lapilli::fs::from_utf8(node_path::join(dir, archive.marker)), 64 * 1024));
        return marker && fields::text(*marker, "version") == archive.version && fields::text(*marker, "sha256") == archive.sha256 && has_required(dir, archive);
    } catch (const std::exception&) {
        return false;
    }
}

bool ensure_installed(const std::string& dir, const PinnedArchive& archive, const InstallDeps& deps) {
    if (is_installed(dir, archive)) return false;
    const auto target = lapilli::fs::from_utf8(dir);
    stdfs::create_directories(target.parent_path());
    const TempFolder stage(".stage-" + archive.id + "-", lapilli::fs::to_utf8(target.parent_path()));
    const std::string file = stage.file(archive.asset);
    deps.download(archive.url, file);
    const std::string actual = file_sha256(file);
    if (actual != archive.sha256) throw std::runtime_error("SHA-256 mismatch for " + archive.asset + ": expected " + archive.sha256 + ", got " + actual);
    const std::string extracted = stage.file("extracted");
    stdfs::create_directory(lapilli::fs::from_utf8(extracted));
    deps.extract(file, extracted, archive.entries);
    if (!has_required(extracted, archive)) throw std::runtime_error("expected files not found in " + archive.asset);
    // What is there without a good marker is an installation of ours that was cut off.
    stdfs::remove_all(target);
    stdfs::rename(lapilli::fs::from_utf8(extracted), target);
    Json marker = Json::object();
    marker["version"] = archive.version;
    marker["asset"] = archive.asset;
    marker["sha256"] = archive.sha256;
    marker["installedAt"] = process::iso_now();
    lapilli::fs::write_file(target / lapilli::fs::from_utf8(archive.marker), lapilli::json::stringify(marker, 2) + "\n");
    return true;
}

} // namespace excubitor::local_postgres
