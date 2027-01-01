// Domain: shared-primitives
// @spec Excubitor の C++ 移行 (native/) / 段4以降の分け方
// mkdtemp(join(tmpdir(), prefix)): a new folder only this user may enter, removed with everything in it at the end.
#pragma once

#include <string>

namespace excubitor {

class TempFolder {
public:
    /** In the system's temporary folder, or in `parent`. Throws std::runtime_error. */
    explicit TempFolder(const std::string& prefix, const std::string& parent = {});
    ~TempFolder();
    TempFolder(const TempFolder&) = delete;
    TempFolder& operator=(const TempFolder&) = delete;

    [[nodiscard]] const std::string& path() const { return path_; }
    [[nodiscard]] std::string file(const std::string& name) const;
    /** The folder stays; its path. */
    std::string keep();

private:
    std::string path_;
    bool kept_ = false;
};

} // namespace excubitor
