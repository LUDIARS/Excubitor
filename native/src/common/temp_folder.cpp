// Domain: shared-primitives
// @spec Excubitor の C++ 移行 (native/) / 段4以降の分け方
#include "common/temp_folder.hpp"

#include "common/node_path.hpp"

#include <lapilli/crypto.hpp>
#include <lapilli/fs.hpp>

#include <filesystem>
#include <stdexcept>

namespace excubitor {

namespace stdfs = std::filesystem;

TempFolder::TempFolder(const std::string& prefix, const std::string& parent) {
    const std::string root = parent.empty() ? lapilli::fs::to_utf8(stdfs::temp_directory_path()) : parent;
    path_ = node_path::join(root, prefix + lapilli::crypto::random_hex(8));
    const auto folder = lapilli::fs::from_utf8(path_);
    std::error_code ec;
    if (!stdfs::create_directory(folder, ec)) throw std::runtime_error("cannot make a temporary folder: " + (ec ? ec.message() : "it exists"));
    // On Windows the user's own temporary folder already keeps others out.
    stdfs::permissions(folder, stdfs::perms::owner_all, ec);
}

TempFolder::~TempFolder() {
    std::error_code ignored;
    if (!kept_) stdfs::remove_all(lapilli::fs::from_utf8(path_), ignored);
}

std::string TempFolder::file(const std::string& name) const { return node_path::join(path_, name); }

std::string TempFolder::keep() {
    kept_ = true;
    return path_;
}

} // namespace excubitor
