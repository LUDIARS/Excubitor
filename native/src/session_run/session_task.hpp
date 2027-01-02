// Domain: session-run
// The product that lets the session's own Claude do the work (spec/feature/session-runner.md, "session-task").
// The runner starts it like any other product. It puts the task into a folder that the session reads, waits until the session says it
// is done, and hands the answer's files to the runner. It asks no model and starts no process.
#pragma once

#include <chrono>
#include <functional>
#include <optional>
#include <string>

namespace excubitor::session_run {

struct SessionTask {
    /** Where the session and this program meet, absolute. It must be new: one session does one task. */
    std::string dir;
    /** This attempt's folder for the files that go back ({filesDir}). */
    std::string out;
    /** The file with the task, as the runner made it ({inputFile.task}). */
    std::string task_file;
    /** What the task is about, one line. May be empty. */
    std::string item;
    /** Where the answer of an earlier step is: `<repository> <branch> <commit>`, as the ledger gives it. May be empty. */
    std::string previous;
};

enum class TaskEnd {
    /** The answer is in `out`. */
    answered = 0,
    /** The folder is in use, or something in it cannot be read or written. */
    unusable = 1,
    /** The session said it is done, but there is no answer that can be handed on. */
    no_answer = 3,
    /** The session said that it could not do it. What it wrote about that is in `out`. */
    gave_up = 4,
};

struct SessionTaskPorts {
    std::function<void(std::chrono::milliseconds)> sleep;
    /** The answer.md at that branch and commit of the session's own clone. Nullopt when it cannot be had. */
    std::function<std::optional<std::string>(const std::string& branch, const std::string& commit)> earlier_answer;
    /** For the log; never the task or the answer. */
    std::function<void(const std::string&)> log;
};

/** Waits for as long as it takes; the runner ends it when the time is up. */
TaskEnd do_session_task(const SessionTask& task, const SessionTaskPorts& ports);

} // namespace excubitor::session_run
