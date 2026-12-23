// Files only this user may read (mode 0600; on Windows the folder's own ACL): keys, tokens, config.enc and
// vault.json, written the way Node writes them.
#pragma once

#include <string>
#include <string_view>

namespace excubitor {

/** writeFileSync(path, text, {mode: 0o600, flag: 'wx'}): false when the file is there already. Makes the folder. */
bool create_private_file(const std::string& path, std::string_view text);

/** Writes a new file beside `path` and puts it in its place: readers see the old one or the new one. Makes the folder. */
void replace_private_file(const std::string& path, std::string_view text);

} // namespace excubitor
