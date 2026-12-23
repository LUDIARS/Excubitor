#include "secret_launcher/private_dir.hpp"

#include "common/node_path.hpp"
#include "common/private_file.hpp"
#include "common/temp_folder.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/process.hpp>
#include <lapilli/text.hpp>

#include <algorithm>
#include <regex>
#include <stdexcept>

#ifndef _WIN32
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace excubitor::secret_launcher {
namespace {

#ifdef _WIN32

/** The access list as `icacls /save` writes it (SDDL): the same in every display language. */
std::string saved_access_list(const std::string& dir) {
    const TempFolder work("acl-read-");
    const std::string file = work.file("acl.txt");
    (void)run_system_tool("icacls.exe", {dir, "/save", file, "/q"});
    const std::string bytes = lapilli::fs::read_file_or_throw(lapilli::fs::from_utf8(file), 1u << 20);
    std::u16string wide;
    for (std::size_t i = 0; i + 1 < bytes.size(); i += 2) {
        wide += static_cast<char16_t>(static_cast<unsigned char>(bytes[i]) | (static_cast<unsigned char>(bytes[i + 1]) << 8));
    }
    if (wide.starts_with(u'\xFEFF')) wide.erase(0, 1);
    const auto lines = lapilli::text::split(lapilli::text::to_utf8(wide), '\n');
    return lines.size() > 1 ? lapilli::text::js_trim(lines[1]) : std::string();
}

void restrict_to_user(const std::string& dir) {
    const std::string sid = current_user_sid();
    // No inherited entries, and everything for this user only, also for files made later.
    (void)run_system_tool("icacls.exe", {dir, "/inheritance:r", "/grant:r", "*" + sid + ":(OI)(CI)F", "/q"});
    static const std::regex kList(R"(D:([A-Z]*)((?:\([^)]*\))*))");
    const std::string saved = saved_access_list(dir);
    std::smatch list;
    if (!std::regex_search(saved, list, kList)) throw std::runtime_error("no DACL in icacls output");
    const std::string entries = list[2].str();
    // One entry: "(A;<flags>;<rights>;;;<sid>)".
    const bool only = std::count(entries.begin(), entries.end(), '(') == 1 && entries.starts_with("(A;") && entries.ends_with(";" + sid + ")");
    if (list[1].str().find('P') == std::string::npos || !only) throw std::runtime_error("secret directory ACL is not limited to the launching user");
}

#else

void restrict_to_user(const std::string& dir) {
    struct stat info {};
    if (::chmod(dir.c_str(), 0700) != 0 || ::stat(dir.c_str(), &info) != 0 || (info.st_mode & 077) != 0 || info.st_uid != ::getuid()) {
        throw std::runtime_error("secret directory is not private to the launching user");
    }
}

#endif

} // namespace

void assert_launch_name(const std::string& name) {
    static const std::regex kName("[a-z0-9][a-z0-9-]{0,62}");
    if (!std::regex_match(name, kName)) throw std::runtime_error("launch name must be lowercase letters, digits and '-' (max 63)");
}

std::string local_app_data(const env::Reader& env) {
    if (const auto given = env.get("LOCALAPPDATA")) return *given;
#ifdef _WIN32
    return node_path::join(env.get("USERPROFILE").value_or("C:\\"), "AppData/Local");
#else
    return node_path::join(env::posix_homedir(env), "AppData/Local");
#endif
}

std::string default_secret_dir(const std::string& name, const env::Reader& env) {
    assert_launch_name(name);
#ifdef _WIN32
    return node_path::join(local_app_data(env), "LUDIARS/secret-launch/" + name);
#else
    const auto given = env.get("XDG_RUNTIME_DIR");
    return node_path::join(given ? *given : node_path::join(env::posix_homedir(env), ".local/state"), "ludiars/secret-launch/" + name);
#endif
}

void ensure_private_dir(const std::string& dir) {
    create_private_folder(dir);
    restrict_to_user(dir);
}

std::string current_user_sid() {
    static const std::regex kSid("S-1-[0-9-]+");
    std::string sid = lapilli::text::split(lapilli::text::js_trim(run_system_tool("whoami.exe", {"/user", "/fo", "csv", "/nh"})), ',').back();
    std::erase(sid, '"');
    if (!std::regex_match(sid, kSid)) throw std::runtime_error("could not read the current user SID");
    return sid;
}

std::string system32(const std::string& tool) { return node_path::join(env::get("SystemRoot").value_or("C:\\Windows"), "System32/" + tool); }

std::string run_system_tool(const std::string& tool, const std::vector<std::string>& arguments) {
    lapilli::process::Spec spec;
    spec.argv = {system32(tool)};
    spec.argv.insert(spec.argv.end(), arguments.begin(), arguments.end());
    const auto run = lapilli::process::run(spec);
    if (!run.ok()) throw std::runtime_error(tool + " failed (" + (run.spawn_error ? run.spawn_error->errno_name : "exit " + std::to_string(run.exit_code)) + ")");
    return run.out;
}

} // namespace excubitor::secret_launcher
