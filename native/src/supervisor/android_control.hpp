// Domain: local-control
// The Android runtime (src/android/): a catalog service with `android: {adb, serial, apk, package,
// activity}` runs as an app on one device. Start installs the repository's APK and launches the
// activity, stop force-stops the package, restart does both; status asks `pidof`. adb runs as a
// finite child (60 s, 64 KiB of output) without a shell and never kills the shared ADB server.
// Only the owning repository may launch (a worktree's .git is a file), and the APK must be a file
// inside it.
#pragma once

#include "supervisor/control_result.hpp"

#include <lapilli/json.hpp>

#include <filesystem>
#include <string>
#include <vector>

namespace excubitor::supervisor {

struct AndroidApp {
    std::string adb;
    std::string serial;
    std::string apk;
    std::string package;
    std::string activity;
};

/** AndroidAppSchema.parse (strict). Throws std::runtime_error naming the first bad field. */
AndroidApp parse_android_app(const lapilli::Json& value);

struct AdbResult {
    int code = 0;
    std::string stdout_text;
    std::string stderr_text;
};

struct AndroidDeps {
    /** lapilli::process::run when empty. */
    CommandRunner run;
};

/** androidTarget: the checked configuration, the repository and the adb runner for its serial. */
class AndroidTarget {
public:
    AndroidTarget(const lapilli::Json& service, const AndroidDeps& deps);

    const AndroidApp& config() const { return config_; }
    const std::filesystem::path& cwd() const { return cwd_; }
    /** adb -s <serial> <args...>; throws when adb could not run to its end. */
    AdbResult run(const std::vector<std::string>& args) const;

private:
    AndroidApp config_;
    std::filesystem::path cwd_;
    std::filesystem::path adb_;
    AndroidDeps deps_;
};

/** repositoryApk: the APK's real path, which must be a .apk file inside `cwd`. */
std::filesystem::path repository_apk(const std::filesystem::path& cwd, const std::string& configured);

/** androidStatus: the service-status payload (pid is always null). Throws on adb failures. */
lapilli::Json android_status(const lapilli::Json& service, const AndroidDeps& deps = {});

/** controlAndroid: never throws; a failure is ok=false with the message. */
ControlResult control_android(const lapilli::Json& service, const std::string& action, const AndroidDeps& deps = {});

} // namespace excubitor::supervisor
