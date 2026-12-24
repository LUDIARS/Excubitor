// Domain: compute
// @spec 実行と解放
#include "colab/files.hpp"

#include "colab/cli.hpp"
#include "common/json_fields.hpp"
#include "common/node_path.hpp"
#include "common/private_file.hpp"

#include <lapilli/crypto.hpp>
#include <lapilli/fs.hpp>
#include <lapilli/text.hpp>

#include <filesystem>
#include <stdexcept>

#ifndef _WIN32
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace excubitor::colab {
namespace {

constexpr std::size_t kMaxProgramBytes = 8 * 1024 * 1024;

std::string file_of(const Job& job, const std::string& name) { return node_path::join(node_path::join(job.folder(), "files"), name); }

/** mkdir(path, {mode: 0o700}): a folder that was not there. */
void make_new_folder(const std::string& path) {
    std::error_code error;
    if (std::filesystem::exists(lapilli::fs::from_utf8(path), error)) throw std::runtime_error("colab_folder_exists");
    create_private_folder(path);
}

} // namespace

std::string read_bounded_file(const std::string& path, std::size_t limit) {
    const auto file = lapilli::fs::from_utf8(path);
    if (!std::filesystem::is_regular_file(file)) throw std::runtime_error("colab_not_a_file");
    return lapilli::fs::read_file_or_throw(file, limit);
}

bool is_artifact(const std::string& bytes, const Json& expected) {
    return bytes.size() <= size_limit(fields::text_or_empty(expected, "name")) && static_cast<double>(bytes.size()) == fields::number(expected, "bytes") &&
           lapilli::crypto::sha256_hex(bytes) == fields::text_or_empty(expected, "sha256");
}

bool is_private_folder(const std::string& path) {
    const auto folder = lapilli::fs::from_utf8(path);
    if (std::filesystem::canonical(folder) != folder || !std::filesystem::is_directory(folder)) return false;
#ifdef _WIN32
    return true;
#else
    struct stat info {};
    return ::stat(path.c_str(), &info) == 0 && info.st_uid == ::getuid() && (info.st_mode & 077) == 0;
#endif
}

std::string stage_program(const Job& job) {
    const std::string path = fields::text_or_empty(job.state["program"], "path");
    const std::string bytes = read_bounded_file(path, kMaxProgramBytes);
    if (lapilli::crypto::sha256_hex(bytes) != fields::text_or_empty(job.state["program"], "sha256")) throw std::runtime_error("colab_program_digest_mismatch");
    make_new_folder(job.folder());
    const std::string copy = node_path::join(job.folder(), path.ends_with(".ipynb") ? "program.ipynb" : "program.py");
    if (!create_private_file(copy, bytes)) throw std::runtime_error("colab_program_exists");
    return copy;
}

Collected collect_files(const Job& job, const Cli& cli, const Signal& signal, const std::function<void()>& check) {
    make_new_folder(node_path::join(job.folder(), "files"));
    const auto download = [&](const std::string& name) {
        check();
        const std::string file = file_of(job, name);
        if (!cli.download(job, name, file, signal)) throw std::runtime_error("colab_download_failed");
        return read_bounded_file(file, size_limit(name));
    };
    const std::string text = download(kResultName);
    if (!lapilli::text::is_valid_utf8(text)) throw std::runtime_error("colab_result_not_text");
    const auto report = parse_result(lapilli::json::parse(text));
    const Json& outputs = job.state["program"]["outputs"];
    if (!report || (*report)["attemptId"] != job.state["request"]["idempotencyKey"] || (*report)["sourceRevision"] != job.state["request"]["sourceRevision"] ||
        (*report)["checkpoints"].size() != outputs.size()) {
        throw std::runtime_error("colab_result_mismatch");
    }
    Collected collected;
    Json own = Json::object();
    own["name"] = kResultName;
    own["bytes"] = text.size();
    own["sha256"] = lapilli::crypto::sha256_hex(text);
    collected.files = Json::array({std::move(own)});
    const Json& checkpoints = (*report)["checkpoints"];
    for (const Json& name : outputs) {
        const Json* entry = nullptr;
        for (const Json& checkpoint : checkpoints) {
            if (checkpoint["name"] == name) entry = &checkpoint;
        }
        if (entry == nullptr) throw std::runtime_error("colab_artifact_missing");
        if (!is_artifact(download(name.get<std::string>()), *entry)) throw std::runtime_error("colab_artifact_digest_mismatch");
        collected.files.push_back(*entry);
    }
    collected.exit_code = (*report)["exitCode"].get<long long>();
    return collected;
}

std::string read_artifact(const Job& job, const Json& file) {
    const std::string name = fields::text_or_empty(file, "name");
    std::string bytes = read_bounded_file(file_of(job, name), size_limit(name));
    if (!is_artifact(bytes, file)) throw std::runtime_error("colab_artifact_digest_mismatch");
    return bytes;
}

} // namespace excubitor::colab
