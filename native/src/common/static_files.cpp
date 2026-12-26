// Domain: shared-primitives
#include "common/static_files.hpp"

#include "common/node_path.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/text.hpp>
#include <lapilli/url.hpp>

#include <algorithm>
#include <array>
#include <filesystem>
#include <utility>

namespace excubitor {
namespace {

constexpr std::array<std::pair<std::string_view, std::string_view>, 34> kTypes = {{
    {"avif", "image/avif"},
    {"bin", "application/octet-stream"},
    {"bmp", "image/bmp"},
    {"css", "text/css; charset=utf-8"},
    {"csv", "text/csv; charset=utf-8"},
    {"eot", "application/vnd.ms-fontobject"},
    {"gif", "image/gif"},
    {"gz", "application/gzip"},
    {"htm", "text/html; charset=utf-8"},
    {"html", "text/html; charset=utf-8"},
    {"ico", "image/x-icon"},
    {"jpeg", "image/jpeg"},
    {"jpg", "image/jpeg"},
    {"js", "text/javascript; charset=utf-8"},
    {"json", "application/json"},
    {"map", "application/json"},
    {"mjs", "text/javascript; charset=utf-8"},
    {"mp3", "audio/mpeg"},
    {"mp4", "video/mp4"},
    {"otf", "font/otf"},
    {"pdf", "application/pdf"},
    {"png", "image/png"},
    {"svg", "image/svg+xml; charset=utf-8"},
    {"tif", "image/tiff"},
    {"tiff", "image/tiff"},
    {"ttf", "font/ttf"},
    {"txt", "text/plain; charset=utf-8"},
    {"wasm", "application/wasm"},
    {"webm", "video/webm"},
    {"webmanifest", "application/manifest+json"},
    {"webp", "image/webp"},
    {"woff", "font/woff"},
    {"woff2", "font/woff2"},
    {"xml", "application/xml; charset=utf-8"},
}};

constexpr std::size_t kMostBytes = 256 * 1024 * 1024;

/** Parts of a path that name a file below the folder and nothing else. */
bool stays_below(const std::string& path) {
    if (path.empty() || path.front() != '/') return false;
    // ':' is a drive or a second stream of a file on Windows.
    if (path.find_first_of(std::string_view("\\:\0", 3)) != std::string::npos || path.find("//") != std::string::npos) return false;
    const auto parts = lapilli::text::js_split(path, "/");
    return std::none_of(parts.begin(), parts.end(), [](const std::string& part) { return part == "." || part == ".."; });
}

} // namespace

std::string mime_type_of(std::string_view file_name) {
    const auto dot = file_name.rfind('.');
    if (dot != std::string_view::npos) {
        const std::string ending = lapilli::text::ascii_lower(file_name.substr(dot + 1));
        const auto found = std::find_if(kTypes.begin(), kTypes.end(), [&ending](const auto& type) { return type.first == ending; });
        if (found != kTypes.end()) return std::string(found->second);
    }
    return "application/octet-stream";
}

std::optional<StaticFile> read_static_file(const std::string& folder, std::string_view url_path) {
    const std::string path = lapilli::url::percent_decode(url_path);
    if (!stays_below(path)) return std::nullopt;
    auto file = lapilli::fs::from_utf8(folder) / lapilli::fs::from_utf8(path.substr(1));
    std::error_code ec;
    if (std::filesystem::is_directory(file, ec)) file /= "index.html";
    if (!std::filesystem::is_regular_file(file, ec)) return std::nullopt;
    return StaticFile{mime_type_of(lapilli::fs::to_utf8(file.filename())), lapilli::fs::read_file_or_throw(file, kMostBytes)};
}

} // namespace excubitor
