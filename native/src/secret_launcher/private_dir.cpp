// Domain: secret-launcher
#include "secret_launcher/private_dir.hpp"

#include "common/errno_name.hpp"
#include "common/node_path.hpp"
#include "common/private_file.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/process.hpp>
#include <lapilli/text.hpp>

#include <memory>
#include <regex>
#include <stdexcept>
#include <type_traits>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#include <aclapi.h>
#include <sddl.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace excubitor::secret_launcher {
namespace {

#ifdef _WIN32

struct LocalMemory {
    void operator()(void* memory) const { LocalFree(memory); }
};
template <typename T>
using Local = std::unique_ptr<std::remove_pointer_t<T>, LocalMemory>;

/** What is wrong with the folder's own access list: it has to hold one entry, which allows this user. "" when nothing is. */
std::string access_problem(std::wstring path, PSID user) {
    PACL list = nullptr;
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    const DWORD failed = GetNamedSecurityInfoW(path.data(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, &list, nullptr, &descriptor);
    if (failed != ERROR_SUCCESS) return errors::win32_error_name(failed);
    const Local<PSECURITY_DESCRIPTOR> descriptor_owner(descriptor);
    SECURITY_DESCRIPTOR_CONTROL control = 0;
    DWORD revision = 0;
    if (!GetSecurityDescriptorControl(descriptor, &control, &revision) || (control & SE_DACL_PROTECTED) == 0) return "it inherits entries";
    void* entry = nullptr;
    if (list == nullptr) return "it has no list";
    if (list->AceCount != 1 || !GetAce(list, 0, &entry)) return std::to_string(list->AceCount) + " entries";
    auto* const allowed = static_cast<ACCESS_ALLOWED_ACE*>(entry);
    if (allowed->Header.AceType != ACCESS_ALLOWED_ACE_TYPE) return "its entry allows nothing";
    return EqualSid(&allowed->SidStart, user) ? "" : "its entry is for somebody else";
}

/** No inherited entries, and everything for this user only, also for files made later. Returns the error. */
DWORD give_to_user_only(std::wstring path, PSID user) {
    std::vector<DWORD> storage((sizeof(ACL) + sizeof(ACCESS_ALLOWED_ACE) + GetLengthSid(user)) / sizeof(DWORD) + 1);
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): Windows takes a raw buffer as the ACL (§C2.5)
    auto* const list = reinterpret_cast<PACL>(storage.data());
    if (!InitializeAcl(list, static_cast<DWORD>(storage.size() * sizeof(DWORD)), ACL_REVISION) ||
        !AddAccessAllowedAceEx(list, ACL_REVISION, OBJECT_INHERIT_ACE | CONTAINER_INHERIT_ACE, FILE_ALL_ACCESS, user)) {
        return GetLastError();
    }
    return SetNamedSecurityInfoW(path.data(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION, nullptr, nullptr, list, nullptr);
}

/**
 * The SIDs are compared themselves: in the text of an access list some have a short name (the built-in
 * administrator is "LA"), which a comparison of texts takes for somebody else.
 */
void restrict_to_user(const std::string& dir) {
    PSID user = nullptr;
    if (!ConvertStringSidToSidW(env::widen(current_user_sid()).c_str(), &user)) throw std::runtime_error("could not read the current user SID");
    const Local<PSID> user_owner(user);
    const std::wstring path = lapilli::fs::from_utf8(dir).make_preferred().wstring();
    const DWORD failed = give_to_user_only(path, user);
    const std::string problem = failed != ERROR_SUCCESS ? errors::win32_error_name(failed) : access_problem(path, user);
    if (!problem.empty()) throw std::runtime_error("secret directory ACL is not limited to the launching user (" + problem + ")");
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
