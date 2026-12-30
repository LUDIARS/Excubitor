// Domain: session-run
#include "session_run/branch_door.hpp"

#include <lapilli/crypto.hpp>
#include <lapilli/fs.hpp>
#include <lapilli/json.hpp>

#include <algorithm>
#include <filesystem>
#include <utility>

namespace excubitor::session_run {

using lapilli::Json;
using std::chrono::milliseconds;

namespace {

constexpr const char* kContract = "cc-run-branch/1";
constexpr const char* kBranch = "claude/run-";
/** Pictures and short films; more belongs somewhere else than in a repository. */
constexpr std::size_t kMaxFiles = 100;
constexpr std::uintmax_t kMaxBytes = 50u << 20;
constexpr std::size_t kMaxName = 200;

bool plain_name(const std::string& name) {
    return !name.empty() && name.size() <= kMaxName && std::all_of(name.begin(), name.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-' || c == '/';
    });
}

long long integer_of(const Json& object, const char* name) {
    const auto it = object.is_object() ? object.find(name) : object.end();
    return object.is_object() && it != object.end() && it->is_number_integer() ? it->get<long long>() : 0;
}

} // namespace

FoundFiles files_under(const std::string& folder) {
    namespace fs = std::filesystem;
    FoundFiles out;
    std::error_code failed;
    const auto root = lapilli::fs::from_utf8(folder);
    if (!fs::exists(root, failed)) return out;
    std::uintmax_t bytes = 0;
    try {
        for (const auto& entry : fs::recursive_directory_iterator(root)) {
            // A link could name a file of the machine that the product was never asked for.
            if (entry.is_symlink()) return {{}, "unusable_name"};
            if (entry.is_directory()) continue;
            if (!entry.is_regular_file()) return {{}, "unusable_name"};
            auto name = lapilli::fs::to_posix(entry.path().lexically_relative(root));
            if (!plain_name(name)) return {{}, "unusable_name"};
            bytes += entry.file_size();
            if (bytes > kMaxBytes) return {{}, "too_large"};
            if (out.files.size() == kMaxFiles) return {{}, "too_many"};
            out.files.push_back({std::move(name), lapilli::fs::to_posix(entry.path())});
        }
    } catch (const fs::filesystem_error&) {
        return {{}, "unreadable"};
    }
    std::sort(out.files.begin(), out.files.end(), [](const FoundFile& a, const FoundFile& b) { return a.name < b.name; });
    return out;
}

BranchDoor::BranchDoor(BranchWriter& branches, const std::string& attempt_id, std::string files_dir, Clock clock, Sleep sleep, BranchDoorSettings settings)
    : branches_(branches), attempt_id_(attempt_id), branch_(kBranch + lapilli::crypto::sha256_hex(attempt_id)), files_dir_(std::move(files_dir)), clock_(std::move(clock)), sleep_(std::move(sleep)), settings_(settings) {}

bool BranchDoor::push() {
    Json document{{"contract", kContract}, {"attemptId", attempt_id_}};
    for (const auto& [call, ask] : asks_) {
        Json one{{"seq", ask.seq}, {"body", lapilli::json::parse(ask.body)}};
        if (call == "finish" && files_) one["files"] = *files_;
        if (call == "finish" && !files_problem_.empty()) one["filesProblem"] = files_problem_;
        document[call] = std::move(one);
    }
    auto text = lapilli::json::stringify(document);
    if (text == pushed_) return true;
    if (!branches_.write(branch_, text)) return false;
    pushed_ = std::move(text);
    return true;
}

void BranchDoor::put_files() {
    if (files_dir_.empty() || files_ || !files_problem_.empty()) return;
    const auto found = files_under(files_dir_);
    if (!found.problem.empty()) {
        files_problem_ = found.problem;
        return;
    }
    if (found.files.empty()) {
        files_problem_ = "none";
        return;
    }
    const auto branch = branch_ + "-files";
    if (const auto commit = branches_.write_files(branch, found.files)) files_ = Json{{"ref", branch}, {"commit", *commit}, {"count", found.files.size()}};
    else files_problem_ = "not_pushed";
}

/** The answer to the last ask of this kind; nullopt while there is none. A newer answer than the one told is needed for a report. */
std::optional<CcAnswer> BranchDoor::answer_to(const std::string& call) {
    const auto text = branches_.read(branch_ + "-cc");
    const auto root = text ? lapilli::json::try_parse(*text) : std::nullopt;
    if (!root || !root->is_object() || root->value("contract", Json()) != Json(kContract) || root->value("attemptId", Json()) != Json(attempt_id_)) return std::nullopt;
    const auto one = root->value(call, Json());
    const auto seq = integer_of(one, "seq");
    auto& ask = asks_.at(call);
    // The answer to an earlier report still says whether to stop.
    if (call == "report" ? seq <= ask.told : seq != ask.seq) return std::nullopt;
    auto body = one.value("body", Json());
    // The key stays at the head office. The runner only has to see that there is one.
    if (call == "claim" && body.is_object() && body.value("granted", Json()) == Json(true)) body["key"] = "kept-at-the-head-office";
    ask.told = seq;
    return CcAnswer{static_cast<int>(integer_of(one, "status")), lapilli::json::stringify(body), true};
}

CcAnswer BranchDoor::post(const std::string& path, const std::string&, const std::string& text) {
    const auto call = path.substr(path.rfind('/') + 1);
    auto body = lapilli::json::parse(text);
    // Who holds the attempt is proved at the head office; a branch can be read by others.
    body.erase("nonce");
    auto& ask = asks_[call];
    if (const auto same = lapilli::json::stringify(body); same != ask.body) {
        ask.body = same;
        ++ask.seq;
    }
    if (call == "finish") put_files();
    const bool there = push();
    if (call == "report") return there ? answer_to(call).value_or(CcAnswer{}) : CcAnswer{};
    if (!there) return {};
    const auto until = clock_() + (call == "finish" ? settings_.finish_answer : settings_.claim_answer);
    for (;;) {
        if (const auto answer = answer_to(call)) return *answer;
        if (clock_() >= until) break;
        sleep_(settings_.look_every);
    }
    // The result is on GitHub and stays there; the head office takes it to the ledger when it can.
    if (call == "finish") return {202, R"({"ok":true,"status":"kept","reason":null})", true};
    return {};
}

} // namespace excubitor::session_run
