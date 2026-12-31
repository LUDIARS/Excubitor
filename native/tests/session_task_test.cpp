// Domain: session-run
// The product whose work the session's Claude does. The test plays the session: it reads the task and writes the answer while the product waits.
#include "session_run/session_task.hpp"
#include "support/test_support.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/test/check.hpp>

#include <filesystem>
#include <functional>
#include <vector>

using namespace excubitor::session_run;
using excubitor::test::TempDir;
namespace fs = std::filesystem;

namespace {

struct World {
    TempDir temp;
    fs::path dir = lapilli::fs::from_utf8(temp.file("work/task"));
    fs::path out = lapilli::fs::from_utf8(temp.file("out"));
    std::vector<std::string> logs;
    int waited = 0;
    std::string item;
    std::string previous;
    std::optional<std::string> earlier;
    std::string asked;
    World() { fs::create_directories(out); }
    void write(const std::string& name, const std::string& text) const { lapilli::fs::write_file(dir / name, text); }
    [[nodiscard]] std::string read(const fs::path& path) const { return lapilli::fs::read_file_or_throw(path, 1u << 20); }
    TaskEnd run(const std::function<void(int)>& session, const std::string& task = "数を足す\n1 と 2\n") {
        lapilli::fs::write_file(lapilli::fs::from_utf8(temp.file("task.txt")), task);
        return do_session_task({lapilli::fs::to_posix(dir), lapilli::fs::to_posix(out), temp.file("task.txt"), item, previous}, {[&](std::chrono::milliseconds) { session(++waited); }, [&](const std::string& branch, const std::string& commit) { return asked = branch + "@" + commit, earlier; }, [&](const std::string& line) { logs.push_back(line); }});
    }
};

} // namespace

LAPILLI_TEST("the task is there before the wait, and the answer goes along with its other files") {
    World world;
    const auto end = world.run([&](int turn) {
        if (turn == 1) {
            LAPILLI_CHECK_EQ(world.read(world.dir / "task.md"), std::string("数を足す\n1 と 2\n"));
            world.write("answer/answer.md", "3");
            world.write("answer/parts/one.txt", "1");
            return; // Not done yet: what is written so far must not be taken.
        }
        LAPILLI_CHECK(fs::is_empty(world.out));
        if (turn == 3) world.write("done", "ok\n");
    });
    LAPILLI_CHECK(end == TaskEnd::answered);
    LAPILLI_CHECK_EQ(world.waited, 3);
    LAPILLI_CHECK_EQ(world.read(world.out / "answer.md"), std::string("3"));
    LAPILLI_CHECK_EQ(world.read(world.out / "parts/one.txt"), std::string("1"));
    for (const auto& line : world.logs) LAPILLI_CHECK(line.find("数") == std::string::npos);
}

LAPILLI_TEST("a session that gives up hands over what it wrote; any mark but ok is giving up") {
    for (const auto* mark : {"failed", "", "OK", "ok but not all"}) {
        World world;
        LAPILLI_CHECK(world.run([&](int) {
            world.write("answer/answer.md", "why not");
            world.write("done", mark);
        }) == TaskEnd::gave_up);
        LAPILLI_CHECK_EQ(world.read(world.out / "answer.md"), std::string("why not"));
    }
}

LAPILLI_TEST("ok without an answer that can be handed on is no answer") {
    const std::vector<std::function<void(World&)>> cases{
        [](World&) {},
        [](World& world) { world.write("answer/other.md", "x"); },
        [](World& world) { world.write("answer/answer.md", ""); },
        [](World& world) {
            world.write("answer/answer.md", "x");
            world.write("answer/a b.txt", "x");
        },
#ifndef _WIN32
        [](World& world) { fs::create_symlink("/etc/hostname", world.dir / "answer/answer.md"); },
        [](World& world) {
            world.write("answer/answer.md", "x");
            fs::create_symlink("/etc/hostname", world.dir / "answer/more.md");
        },
#endif
    };
    for (const auto& each : cases) {
        World world;
        LAPILLI_CHECK(world.run([&](int) {
            each(world);
            world.write("done", "ok");
        }) == TaskEnd::no_answer);
        LAPILLI_CHECK(!fs::exists(world.out / "more.md") && !fs::exists(world.out / "a b.txt"));
    }
}

LAPILLI_TEST("a folder that another task used is left alone") {
    World world;
    world.write("done", "ok");
    LAPILLI_CHECK(world.run([](int) { LAPILLI_CHECK(false); }) == TaskEnd::unusable);
    LAPILLI_CHECK(!fs::exists(world.dir / "task.md"));
    // Empty is as good as new.
    fs::remove(world.dir / "done");
    LAPILLI_CHECK(world.run([&](int) {
        world.write("answer/answer.md", "x");
        world.write("done", "ok");
    }) == TaskEnd::answered);
}

LAPILLI_TEST("a mark that is no plain file is not the mark") {
    World world;
    LAPILLI_CHECK(world.run([&](int turn) {
        if (turn == 1) {
            world.write("answer/answer.md", "x");
            fs::create_directory(world.dir / "done");
        } else {
            fs::remove(world.dir / "done");
            world.write("done", "ok");
        }
    }) == TaskEnd::answered);
    LAPILLI_CHECK_EQ(world.waited, 2);
}

LAPILLI_TEST("what it is about and the answer before it are there before the task") {
    World world;
    const auto branch = "claude/run-" + std::string(64, 'a') + "-files";
    const std::string commit(40, 'b');
    world.item = "PR-7";
    world.previous = "ludiars/runs " + branch + " " + commit;
    world.earlier = "前の答え\n";
    LAPILLI_CHECK(world.run([&](int) {
        LAPILLI_CHECK_EQ(world.read(world.dir / "context.md"), std::string("対象: PR-7\n前の段の答え: previous/answer.md\n"));
        LAPILLI_CHECK_EQ(world.read(world.dir / "previous/answer.md"), std::string("前の答え\n"));
        world.write("answer/answer.md", "x");
        world.write("done", "ok");
    }) == TaskEnd::answered);
    LAPILLI_CHECK_EQ(world.asked, branch + "@" + commit);
    LAPILLI_CHECK(!fs::exists(world.out / "previous"));
}

LAPILLI_TEST("without the answer before it the task is not shown") {
    const auto branch = "claude/run-" + std::string(64, 'a') + "-files";
    for (const auto& previous : {"ludiars/runs " + branch + " " + std::string(40, 'b'), "ludiars/runs main " + std::string(40, 'b'), "ludiars/runs " + branch + " HEAD", branch + " " + std::string(40, 'b'), std::string("x")}) {
        World world;
        world.previous = previous;
        LAPILLI_CHECK(world.run([](int) { LAPILLI_CHECK(false); }) == TaskEnd::unusable);
        LAPILLI_CHECK(!fs::exists(world.dir / "task.md"));
    }
}
