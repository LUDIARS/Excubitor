// Domain: startup-preflight
#include "preflight/public_settings.hpp"

#ifdef __linux__
#include "common/json_fields.hpp"
#include "common/node_path.hpp"
#include "secrets/config_paths.hpp"
#include "supervisor/settings.hpp"

#include <lapilli/fs.hpp>

#include <string>

namespace excubitor::preflight {

Json with_public_settings(const Json& service, const EnvSources& sources, Checks& out) {
    if (sources.env.get("EXCUBITOR_SETTINGS") != "1" || fields::text_or_empty(service, "runtime") != "native") return service;
    const std::string code = fields::text_or_empty(service, "code");
    const Json* policies = fields::member(sources.config.value(), "settingsPolicy");
    const Json* policy = policies == nullptr ? nullptr : fields::member(*policies, code.c_str());
    const Json* allowed = policy == nullptr ? nullptr : fields::member(*policy, "public");
    if (allowed == nullptr || allowed->empty()) return service;

    constexpr std::size_t kMaxVaultBytes = 64u << 20;
    const auto path = node_path::join(secrets::vault_dir(sources.env), "vault.json");
    const auto read = lapilli::fs::read_file(lapilli::fs::from_utf8(path), kMaxVaultBytes);
    if (read.status == lapilli::fs::ReadStatus::missing) return service;
    const auto document = lapilli::json::try_parse(read.bytes);
    const Json* all = document ? fields::member(*document, "public_settings") : nullptr;
    const Json* saved = all == nullptr ? nullptr : fields::member(*all, code.c_str());
    if (saved == nullptr) return service;
    Json configured = service;
    for (const auto& [name, value] : saved->items()) {
        try {
            supervisor::settings::validate(service, *policy, name, value.get<std::string>());
            configured["env"][name] = value;
            out.push_back({"settings.public", Status::ok, name, "今の許可に合う"});
        } catch (const std::exception&) {
            out.push_back({"settings.public", Status::fail, name, "保存した値が今の許可に合わない"});
        }
    }
    return configured;
}

} // namespace excubitor::preflight
#else
namespace excubitor::preflight {

Json with_public_settings(const Json& service, const EnvSources&, Checks&) { return service; }

} // namespace excubitor::preflight
#endif
