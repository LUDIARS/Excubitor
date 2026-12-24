// Domain: secret-launcher
#include "secret_launcher/secret_file.hpp"

#include "common/node_path.hpp"
#include "common/private_file.hpp"

#include <lapilli/crypto.hpp>
#include <lapilli/fs.hpp>

#include <filesystem>
#include <fstream>
#include <regex>
#include <stdexcept>
#include <system_error>
#include <thread>

namespace excubitor::secret_launcher {
namespace {

namespace stdfs = std::filesystem;

/** As good as it gets: old blocks that the file system keeps are covered only by disk encryption. */
void write_zeros(const stdfs::path& path) {
    std::error_code error;
    const auto size = stdfs::file_size(path, error);
    if (error || size == 0) return;
    std::fstream file(path, std::ios::binary | std::ios::in | std::ios::out);
    const std::string zeros(static_cast<std::size_t>(size), '\0');
    file.write(zeros.data(), static_cast<std::streamsize>(zeros.size()));
    file.flush();
}

} // namespace

bool is_secret_file_name(const std::string& name) {
    static const std::regex kName(R"(secret-[0-9a-f]{16}(?:\.[a-z0-9]{1,8})?)");
    return std::regex_match(name, kName);
}

std::string write_secret_file(const std::string& dir, const std::string& content, const std::string& extension) {
    const std::string name = "secret-" + lapilli::crypto::random_hex(8) + extension;
    if (!is_secret_file_name(name)) throw std::runtime_error("invalid secret file extension");
    std::string path = node_path::join(dir, name);
    if (!create_private_file(path, content)) throw std::runtime_error("a secret file of this name is there already");
    return path;
}

bool remove_secret_file(const std::string& path, const RemoveOptions& options) {
    const auto file = lapilli::fs::from_utf8(path);
    for (int attempt = 1;; ++attempt) {
        std::error_code error;
        if (!stdfs::exists(file, error) && !error) return true;
        write_zeros(file);
        if (stdfs::remove(file, error) || !error) return true;
        const bool in_use = error == std::errc::permission_denied || error == std::errc::device_or_resource_busy || error == std::errc::operation_not_permitted;
        if ((!in_use && error.category() != std::system_category()) || attempt >= options.attempts) return false;
        std::this_thread::sleep_for(options.wait);
    }
}

Swept sweep_leftovers(const std::string& dir) {
    Swept swept;
    std::vector<std::string> names;
    for (const auto& entry : stdfs::directory_iterator(lapilli::fs::from_utf8(dir))) names.push_back(lapilli::fs::to_utf8(entry.path().filename()));
    for (const auto& name : names) {
        if (!is_secret_file_name(name)) continue;
        if (remove_secret_file(node_path::join(dir, name))) ++swept.removed;
        else ++swept.failed;
    }
    return swept;
}

} // namespace excubitor::secret_launcher
