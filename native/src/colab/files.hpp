// Domain: compute
// The files of a Colab job (src/colab/artifacts.ts, artifact-integrity.ts): the registered program is copied into a folder of the
// job's own after its digest was checked, and what the job made is taken over only when its report names it with the right
// size and digest.
#pragma once

#include "colab/journal.hpp"

#include <functional>
#include <string>

namespace excubitor::colab {

class Cli;
struct Signal;

/** A whole regular file of at most `limit` bytes. Throws. */
std::string read_bounded_file(const std::string& path, std::size_t limit);

/** verifyArtifactBytes */
bool is_artifact(const std::string& bytes, const Json& expected);

/** privateJobRoot: a real folder, this user's, closed to others. */
bool is_private_folder(const std::string& path);

/** stageColabProgram: the copy's path. Throws. */
std::string stage_program(const Job& job);

struct Collected {
    /** [{name, bytes, sha256}], the report first. */
    Json files;
    long long exit_code = 0;
};
/** snapshotColabArtifacts. Throws when anything is missing or not as reported, or when `check` does. */
Collected collect_files(const Job& job, const Cli& cli, const Signal& signal, const std::function<void()>& check);

/** readColabArtifact: checked again. Throws. */
std::string read_artifact(const Job& job, const Json& file);

} // namespace excubitor::colab
