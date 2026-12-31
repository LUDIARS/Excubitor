// Domain: session-run
// excubitor-session-task: a product of the session runner whose work the session's own Claude does (spec/feature/session-runner.md).
//   excubitor-session-task --dir <folder the session reads> --out <{filesDir}> --task-file <{inputFile.task}>
// Exit: 0 answered, 1 the folder is in use or unusable, 2 wrong use, 3 no answer, 4 the session could not do it.
#include "common/env.hpp"
#include "common/node_path.hpp"
#include "session_run/session_task.hpp"

#include <cstdio>
#include <string>
#include <thread>
#include <vector>

namespace {

namespace run = excubitor::session_run;

int run_with(const std::vector<std::string>& args) {
    run::SessionTask task;
    bool usable = args.size() == 6;
    for (std::size_t i = 0; usable && i < args.size(); i += 2) {
        auto* field = args[i] == "--dir" ? &task.dir : args[i] == "--out" ? &task.out : args[i] == "--task-file" ? &task.task_file : nullptr;
        usable = field != nullptr && field->empty() && !args[i + 1].empty();
        if (usable) *field = args[i + 1];
    }
    if (!usable || !excubitor::node_path::is_absolute(task.dir) || !excubitor::node_path::is_absolute(task.out) || !excubitor::node_path::is_absolute(task.task_file)) {
        std::fprintf(stderr, "usage: excubitor-session-task --dir <absolute folder> --out <absolute folder> --task-file <absolute file>\n");
        return 2;
    }
    const auto end = run::do_session_task(task, {[](std::chrono::milliseconds time) { std::this_thread::sleep_for(time); }, [](const std::string& line) {
                                                     std::fprintf(stderr, "excubitor-session-task: %s\n", line.c_str());
                                                 }});
    return static_cast<int>(end);
}

} // namespace

#ifdef _WIN32
int wmain(int argc, wchar_t** argv) {
    std::vector<std::string> args;
    for (int i = 1; i < argc; ++i) args.push_back(excubitor::env::narrow(argv[i]));
    return run_with(args);
}
#else
int main(int argc, char** argv) { return run_with({argv + 1, argv + argc}); }
#endif
