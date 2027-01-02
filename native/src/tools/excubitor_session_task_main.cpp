// Domain: session-run
// excubitor-session-task: a product of the session runner whose work the session's own Claude does (spec/feature/session-runner.md).
//   excubitor-session-task --dir <folder the session reads> --out <{filesDir}> --task-file <{inputFile.task}> [--item <{input.item?}>] [--previous <{input.previous?}> --repository <the clone>]
// Exit: 0 answered, 1 the folder is in use or unusable, 2 wrong use, 3 no answer, 4 the session could not do it.
#include "common/env.hpp"
#include "common/node_path.hpp"
#include "session_run/branch_door.hpp"
#include "session_run/session_task.hpp"

#include <cstdio>
#include <map>
#include <string>
#include <thread>
#include <vector>

namespace {

namespace run = excubitor::session_run;

int run_with(const std::vector<std::string>& args) {
    run::SessionTask task;
    run::RunBranch place;
    const std::map<std::string, std::string*> fields{{"--dir", &task.dir}, {"--out", &task.out}, {"--task-file", &task.task_file}, {"--item", &task.item}, {"--previous", &task.previous}, {"--repository", &place.repository}};
    bool usable = args.size() % 2 == 0;
    for (std::size_t i = 0; usable && i < args.size(); i += 2) {
        const auto field = fields.find(args[i]);
        usable = field != fields.end() && field->second->empty();
        if (usable) *field->second = args[i + 1];
    }
    for (const auto* path : {&task.dir, &task.out, &task.task_file}) usable = usable && excubitor::node_path::is_absolute(*path);
    // The answer of a step before is in the same repository as the results.
    if (!usable || (!task.previous.empty() && !excubitor::node_path::is_absolute(place.repository))) {
        std::fprintf(stderr, "usage: excubitor-session-task --dir <folder> --out <folder> --task-file <file> [--item <text>] [--previous <place> --repository <clone>]   (absolute paths)\n");
        return 2;
    }
    run::SessionTaskPorts ports;
    ports.sleep = [](std::chrono::milliseconds time) { std::this_thread::sleep_for(time); };
    ports.earlier_answer = [&place](const std::string& branch, const std::string& commit) { return run::read_answer(place, branch, commit); };
    ports.log = [](const std::string& line) { std::fprintf(stderr, "excubitor-session-task: %s\n", line.c_str()); };
    return static_cast<int>(run::do_session_task(task, ports));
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
