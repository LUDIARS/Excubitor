// Domain: local-control
#include "local_control/endpoint.hpp"

#include "lapilli/crypto.hpp"
#include "lapilli/text.hpp"

#include <vector>

namespace excubitor::local_control {

std::string service_name(const env::Reader& reader, std::string_view fallback) {
    if (auto value = reader.get("EXCUBITOR_SERVICE_NAME")) {
        std::string trimmed = lapilli::text::js_trim(*value);
        if (!trimmed.empty()) return trimmed;
    }
    return std::string(fallback);
}

std::string windows_account(const env::Reader& reader, long uid) {
    // [USERDOMAIN, USERNAME ?? USER].filter(Boolean).join('\\') || `uid-${uid}`
    std::vector<std::string> parts;
    if (auto domain = reader.get("USERDOMAIN"); domain && !domain->empty()) parts.push_back(*domain);
    std::optional<std::string> user = reader.get("USERNAME");
    if (!user) user = reader.get("USER");
    if (user && !user->empty()) parts.push_back(*user);
    if (parts.empty()) return "uid-" + std::to_string(uid);
    return lapilli::text::js_join(parts, "\\");
}

std::string windows_pipe_name(std::string_view account, std::string_view service) {
    std::string material = env::locale_lower_en_us(account);
    material.push_back('\0');
    material += env::locale_lower_en_us(service);
    return std::string(kWindowsPipePrefix) + "-" + lapilli::crypto::sha256_hex(material).substr(0, 16);
}

std::string endpoint(const env::Reader& reader, long uid) {
    if (auto configured = reader.get("EXCUBITOR_CONTROL_ENDPOINT"); configured && !configured->empty()) {
        return *configured;
    }
#ifdef _WIN32
    return windows_pipe_name(windows_account(reader, uid), service_name(reader, "Excubitor"));
#else
    std::string runtime_dir;
    if (auto xdg = reader.get("XDG_RUNTIME_DIR"); xdg && !xdg->empty()) runtime_dir = *xdg;
    else runtime_dir = env::posix_tmpdir(reader);
    while (runtime_dir.size() > 1 && runtime_dir.back() == '/') runtime_dir.pop_back();
    return runtime_dir + "/excubitor-control-v1-" + std::to_string(uid) + ".sock";
#endif
}

bool is_windows_named_pipe(std::string_view endpoint) noexcept {
    return lapilli::text::starts_with(endpoint, "\\\\.\\pipe\\");
}

} // namespace excubitor::local_control
