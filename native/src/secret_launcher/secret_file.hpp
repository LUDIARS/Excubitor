// Domain: secret-launcher
// The temporary files that hold a secret for a started program (src/secret-launcher/secret-file.ts).
#pragma once

#include <chrono>
#include <string>

namespace excubitor::secret_launcher {

/** Is it one of ours ("secret-<16 hex>" with a short ending)? A sweep touches nothing else. */
bool is_secret_file_name(const std::string& name);

/** A new file in `dir`; its path. `extension` is "" or like ".conf". Throws. */
std::string write_secret_file(const std::string& dir, const std::string& content, const std::string& extension = {});

struct RemoveOptions {
    /** Again while another process (the started program, on Windows) still holds it open. */
    int attempts = 25;
    std::chrono::milliseconds wait{200};
};
/** Writes zeros over it and deletes it; true once it is gone. */
bool remove_secret_file(const std::string& path, const RemoveOptions& options = {});

struct Swept {
    int removed = 0;
    int failed = 0;
};
/** Files left by a launch that was killed before it could clean up. */
Swept sweep_leftovers(const std::string& dir);

} // namespace excubitor::secret_launcher
