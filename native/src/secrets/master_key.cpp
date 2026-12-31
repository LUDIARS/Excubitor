// Domain: secrets
#include "secrets/master_key.hpp"

#include "secrets/config_paths.hpp"
#include "secrets/key_store.hpp"

#include <lapilli/crypto.hpp>

#ifdef _WIN32
#include <windows.h>
#include <lmcons.h>
#else
#include <pwd.h>
#include <unistd.h>
#endif

namespace excubitor::secrets {

namespace {

constexpr std::size_t kMasterKeyBytes = 32;

} // namespace

MasterKeys::MasterKeys(const env::Reader& env) : env_(env) {}

const std::string& MasterKeys::current() {
    if (cached_) return *cached_;
    if (auto override_key = env_.get("EXCUBITOR_MASTER_KEY"); override_key && !override_key->empty()) {
        cached_ = *override_key;
        return *cached_;
    }
    const KeyLocation location = key_location(master_key_dir(env_), "master.key");
    std::optional<std::string> key = load_stored_key(location);
    if (!key) throw KeyStoreError("master key is missing: " + location.path);
    if (key->size() != kMasterKeyBytes) throw KeyStoreError("master key has an unexpected length");
    cached_ = lapilli::crypto::base64_encode(*key);
    lapilli::crypto::cleanse(*key);
    return *cached_;
}

std::vector<std::string> MasterKeys::legacy() const {
    if (auto override_key = env_.get("EXCUBITOR_MASTER_KEY"); override_key && !override_key->empty()) return {};
    return {"excubitor:" + host_name() + ":" + user_name()};
}

void ensure_master_key(const env::Reader& env) {
    if (auto override_key = env.get("EXCUBITOR_MASTER_KEY"); override_key && !override_key->empty()) return;
    std::string key = load_or_create_key(key_location(master_key_dir(env), "master.key"));
    lapilli::crypto::cleanse(key);
}

std::string host_name() {
#ifdef _WIN32
    // libuv's uv_os_gethostname uses GetHostNameW: the DNS host name.
    wchar_t buffer[256];
    DWORD size = 256;
    if (!GetComputerNameExW(ComputerNameDnsHostname, buffer, &size)) return {};
    return env::narrow(std::wstring_view(buffer, size));
#else
    char buffer[256] = {};
    if (gethostname(buffer, sizeof buffer - 1) != 0) return {};
    return buffer;
#endif
}

std::string user_name() {
#ifdef _WIN32
    wchar_t buffer[UNLEN + 1];
    DWORD size = UNLEN + 1;
    if (!GetUserNameW(buffer, &size) || size == 0) return {};
    return env::narrow(std::wstring_view(buffer, size - 1));
#else
    const passwd* entry = getpwuid(geteuid());
    return entry != nullptr && entry->pw_name != nullptr ? entry->pw_name : "";
#endif
}

} // namespace excubitor::secrets
