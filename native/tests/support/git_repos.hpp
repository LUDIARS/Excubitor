// Domain: test-environment
// Real git repositories in a temp folder.
#pragma once

#include "process/exec_capture.hpp"
#include "support/test_support.hpp"

#include <lapilli/test/check.hpp>

#include <chrono>
#include <string>
#include <vector>

namespace excubitor::test {

inline std::string git(const std::string& cwd, std::vector<std::string> args) {
    std::vector<std::string> all{"-c", "user.name=t", "-c", "user.email=t@example.invalid", "-c", "commit.gpgsign=false", "-c", "init.defaultBranch=main"};
    all.insert(all.end(), args.begin(), args.end());
    const auto result = process::exec_capture("git", all, cwd, std::chrono::seconds(20));
    LAPILLI_CHECK(result.ok);
    return result.stdout_text;
}

/** An origin, a clone in `work`, and a second clone that commits to the origin. */
struct Repos {
    test::TempDir dir;
    std::string work = dir.file("work");
    std::string other = dir.file("other");
    Repos() {
        dir.write("other/server/a.txt", "1\n");
        git(other, {"init", "-q"});
        git(other, {"add", "-A"});
        git(other, {"commit", "-q", "-m", "first"});
        git(dir.str(), {"clone", "-q", "--bare", other, dir.file("origin.git")});
        git(other, {"remote", "add", "origin", dir.file("origin.git")});
        git(dir.str(), {"clone", "-q", dir.file("origin.git"), work});
    }
    void push(const std::string& file, const std::string& text) {
        dir.write("other/" + file, text);
        git(other, {"add", "-A"});
        git(other, {"commit", "-q", "-m", "change " + file});
        git(other, {"push", "-q", "origin", "HEAD"});
    }
};

} // namespace excubitor::test
