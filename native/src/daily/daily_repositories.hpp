// Domain: update
// The repositories the daily update walks (src/update/daily/repositories.ts, build.ts):
//   - every git checkout directly under the Ars root (not hidden, not a link, `.git` a real
//     folder), with the catalog services that live inside it; Excubitor's own checkout last;
//   - prepare: clean tree, a branch with a remote, fetch, and the upstream a fast-forward of HEAD;
//   - assertExpected: the branch and HEAD are still what the run recorded and nothing was edited
//     (submodule pointers aside; inside each submodule nothing either);
//   - build: npm ci / install for every package (and its frontend), each build_command once per
//     folder, docker compose build, then `npm run build` where there is a build script.
#pragma once
#include "daily/daily_command.hpp"
#include <lapilli/json.hpp>
#include <string>
#include <vector>

namespace excubitor::daily {

using lapilli::Json;

struct DailyRepository {
    std::string path;
    /** The catalog services whose cwd (or compose file's folder) is inside `path`. */
    Json services = Json::array();
};

struct PreparedRepository {
    std::string branch;
    std::string before;
    std::string after;
};

/** containsPath(root, child): child resolved is root or below it. */
bool contains_path(const std::string& root, const std::string& child);

/** dailyRepositories. Throws when the root cannot be read. */
std::vector<DailyRepository> daily_repositories(const std::string& root, const Json& services, const std::string& self_root);

/** prepareRepository. Throws with Node's messages. */
PreparedRepository prepare_repository(const std::string& path, const DailyCommand& command);

/** assertExpectedRepository. Throws with Node's messages. */
void assert_expected_repository(const std::string& path, const std::string& branch, const std::vector<std::string>& hashes,
                                const DailyCommand& command);

/** buildDailyRepository. Throws the first failing command's error. */
void build_daily_repository(const std::string& path, const Json& services, const DailyCommand& command);

} // namespace excubitor::daily
