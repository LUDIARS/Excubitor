// Domain: session-run
#include "session_run/session_task.hpp"

#include "session_run/branch_door.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/text.hpp>

#include <algorithm>
#include <exception>
#include <filesystem>
#include <optional>
#include <string_view>
#include <system_error>
#include <utility>

namespace excubitor::session_run {

namespace {

namespace fs = std::filesystem;

constexpr const char* kTask = "task.md";
constexpr const char* kAnswers = "answer";
constexpr const char* kAnswer = "answer.md";
constexpr const char* kDone = "done";
constexpr std::size_t kMaxTask = 1u << 20;
constexpr std::chrono::milliseconds kLook{1000};

/** The mark, once it is there: "ok", or anything else. A link or a folder of that name is not the mark. */
std::optional<std::string> mark_in(const fs::path& dir) {
    std::error_code failed;
    if (fs::symlink_status(dir / kDone, failed).type() != fs::file_type::regular) return std::nullopt;
    return lapilli::text::js_trim(lapilli::fs::read_file_or_throw(dir / kDone, 1024));
}

/** True when there is an answer.md with something in it among what was handed over. */
bool hand_over(const fs::path& answers, const fs::path& out, const std::function<void(const std::string&)>& log) {
    const auto found = files_under(lapilli::fs::to_posix(answers));
    if (!found.problem.empty()) {
        log("the answer's files cannot be handed on: " + found.problem);
        return false;
    }
    bool answered = false;
    for (const auto& file : found.files) {
        const auto to = out / lapilli::fs::from_utf8(file.name);
        fs::create_directories(to.parent_path());
        fs::copy_file(lapilli::fs::from_utf8(file.path), to);
        if (file.name == kAnswer) answered = fs::file_size(to) > 0;
    }
    log(std::to_string(found.files.size()) + " file(s) handed over");
    return answered;
}

/** `<repository> <branch> <commit>`; the branch is one that a runner made. */
std::optional<std::pair<std::string, std::string>> place_of(const std::string& previous) {
    constexpr std::string_view kBranch = "claude/run-";
    constexpr std::string_view kFiles = "-files";
    const auto hex = [](std::string_view text) { return std::all_of(text.begin(), text.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); }); };
    const auto first = previous.find(' ');
    const auto last = previous.rfind(' ');
    if (first == std::string::npos || first == last) return std::nullopt;
    auto branch = previous.substr(first + 1, last - first - 1);
    auto commit = previous.substr(last + 1);
    const std::string_view name = branch;
    if (name.size() != kBranch.size() + 64 + kFiles.size() || !name.starts_with(kBranch) || !name.ends_with(kFiles) || !hex(name.substr(kBranch.size(), 64))) return std::nullopt;
    if (commit.size() != 40 || !hex(commit)) return std::nullopt;
    return std::pair{std::move(branch), std::move(commit)};
}

/** What the task is about and the answer before it, next to the task. False when the answer before it cannot be had: without it the work would be another. */
bool put_context(const SessionTask& task, const fs::path& dir, const SessionTaskPorts& ports) {
    std::string context;
    if (!task.item.empty()) context += "対象: " + task.item + "\n";
    if (!task.previous.empty()) {
        const auto place = place_of(task.previous);
        const auto answer = place ? ports.earlier_answer(place->first, place->second) : std::nullopt;
        if (!answer) {
            ports.log("the answer of the step before cannot be read");
            return false;
        }
        lapilli::fs::write_file(dir / "previous" / kAnswer, *answer);
        context += "前の段の答え: previous/answer.md\n";
    }
    if (!context.empty()) lapilli::fs::write_file(dir / "context.md", context);
    return true;
}

} // namespace

TaskEnd do_session_task(const SessionTask& task, const SessionTaskPorts& ports) {
    try {
        const auto dir = lapilli::fs::from_utf8(task.dir);
        const auto text = lapilli::fs::read_file_or_throw(lapilli::fs::from_utf8(task.task_file), kMaxTask);
        fs::create_directories(dir.parent_path());
        // What is there already belongs to another task, whose answer must not pass for this one's.
        if (!fs::create_directory(dir) && !fs::is_empty(dir)) {
            ports.log("the task's folder is in use");
            return TaskEnd::unusable;
        }
        if (!put_context(task, dir, ports)) return TaskEnd::unusable;
        fs::create_directory(dir / kAnswers);
        // The session waits for this name, so it must not see half of it.
        lapilli::fs::write_file_atomic(dir / kTask, text);
        ports.log("the task is there; waiting for the session");
        auto mark = mark_in(dir);
        for (; !mark; mark = mark_in(dir)) ports.sleep(kLook);
        const bool answered = hand_over(dir / kAnswers, lapilli::fs::from_utf8(task.out), ports.log);
        if (*mark != "ok") {
            ports.log("the session could not do it");
            return TaskEnd::gave_up;
        }
        if (!answered) ports.log("there is no answer.md");
        return answered ? TaskEnd::answered : TaskEnd::no_answer;
    } catch (const std::exception&) {
        // Its text can hold a path that the session chose.
        ports.log("the task's folder cannot be read or written");
        return TaskEnd::unusable;
    }
}

} // namespace excubitor::session_run
