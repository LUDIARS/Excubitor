// Domain: update
// @spec Excubitor service update
// The steps that bring a service's checkout up to date and build it (src/update/steps.ts), used by an
// update here and by a request from another site. A step never throws: it says what happened, and the
// caller stops at the first one that failed.
#pragma once

#include "process/exec_capture.hpp"
#include "update/checkout.hpp"

#include <lapilli/json.hpp>

#include <optional>
#include <string>
#include <vector>

namespace excubitor::update {

class Progress;

struct StepResult {
    std::string step;
    bool ok = false;
    std::string detail;

    [[nodiscard]] Json to_json() const { return Json{{"step", step}, {"ok", ok}, {"detail", detail}}; }
};
Json steps_json(const std::vector<StepResult>& steps);

struct RepoReady {
    /** The checkout's root, where git runs. */
    std::string repo_dir;
    /** The service's own folder, where its packages are installed. */
    std::string work_dir;
    std::string branch;
};
struct RepoCheck {
    std::optional<RepoReady> ready;
    StepResult failure;
};

class UpdateSteps {
public:
    UpdateSteps(const Checkouts& checkouts, process::ExecCapture exec);

    /** checkRepoReady: a git checkout, nothing uncommitted, on a branch. */
    [[nodiscard]] RepoCheck check_ready(const Json& service) const;
    /** fastForwardFromOrigin: main, then this branch, then the submodules; up to the first failure. The units fetch, merge and submodules. */
    [[nodiscard]] std::vector<StepResult> fast_forward(const std::string& repo_dir, const std::string& branch, Progress& progress) const;
    /** syncSubmodules: nullopt without .gitmodules. */
    [[nodiscard]] std::optional<StepResult> sync_submodules(const std::string& repo_dir) const;
    /** No package-manager step on the native-only build. */
    [[nodiscard]] std::optional<StepResult> install(const std::string& dir, bool prefer_offline = false, const std::string& prefix = {}) const;
    /** A Node.js service whose packages would have to be installed too: this build does not, so its update is refused before anything changes. */
    [[nodiscard]] static std::optional<StepResult> packages_needed(const Json& service, const std::string& work_dir);
    /** Only an explicit build command from the trusted catalog. */
    [[nodiscard]] std::optional<StepResult> build(const Json& service, const std::string& repo_dir, bool automatic) const;
private:
    const Checkouts& checkouts_;
    process::ExecCapture exec_;
};



/** build() ran the build_command where a start or restart would: that one need not run it again. */
bool build_is_the_one_of_start(const Json& service);
/** tail: trimmed, the last 800 characters. */
std::string output_tail(const std::string& text);

} // namespace excubitor::update
