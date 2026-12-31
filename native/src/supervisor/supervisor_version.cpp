// Domain: local-control
#include "supervisor/supervisor_version.hpp"

#include "common/node_path.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/json.hpp>

#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <system_error>

namespace excubitor::supervisor {

std::string supervisor_version_text(long long pid, const std::string& started_at, const std::optional<std::string>& hash) {
    lapilli::Json document = lapilli::Json::object();
    document["pid"] = pid;
    document["started_at"] = started_at;
    document["hash"] = hash ? lapilli::Json(*hash) : lapilli::Json(nullptr);
    return lapilli::json::stringify(document);
}

void publish_supervisor_version(const std::string& root_dir, long long pid, const std::string& started_at,
                                const std::optional<std::string>& hash) {
    const std::string folder = node_path::join(root_dir, "data");
    const auto native_folder = lapilli::fs::from_utf8(folder);
    std::error_code ec;
    std::filesystem::create_directories(native_folder, ec);
    const auto path = lapilli::fs::from_utf8(node_path::join(folder, "supervisor-version.json"));
    auto temporary = path;
    temporary += "." + std::to_string(pid) + ".tmp";
    const std::string text = supervisor_version_text(pid, started_at, hash);
    try {
        {
            std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
            if (!out) throw std::runtime_error("cannot write " + lapilli::fs::to_utf8(temporary));
            out.write(text.data(), static_cast<std::streamsize>(text.size()));
            if (!out) throw std::runtime_error("cannot write " + lapilli::fs::to_utf8(temporary));
        }
#ifndef _WIN32
        std::filesystem::permissions(temporary, std::filesystem::perms::owner_read | std::filesystem::perms::owner_write,
                                     std::filesystem::perm_options::replace, ec);
#endif
        std::filesystem::rename(temporary, path);
    } catch (...) {
        std::filesystem::remove(temporary, ec);
        throw;
    }
    std::filesystem::remove(temporary, ec);
}

} // namespace excubitor::supervisor
