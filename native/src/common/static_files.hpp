// Domain: shared-primitives
// A built page's files (serveStatic of @hono/node-server): the file a URL path names under a folder, index.html for a folder.
#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace excubitor {

struct StaticFile {
    std::string content_type;
    std::string body;
};

/** Null when there is no such file, or the path leaves the folder. `url_path` begins with '/'. */
std::optional<StaticFile> read_static_file(const std::string& folder, std::string_view url_path);

/** getMimeType of Hono; "application/octet-stream" for what it does not know. */
std::string mime_type_of(std::string_view file_name);

} // namespace excubitor
