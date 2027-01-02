// Domain: startup-preflight
#include "preflight/env_checks.hpp"

#include "common/json_fields.hpp"
#include "common/local_redis.hpp"
#include "preflight/platform.hpp"
#include "preflight/public_settings.hpp"
#include "process/inject.hpp"

#include <lapilli/text.hpp>

#include <algorithm>
#include <map>
#include <optional>
#include <set>

namespace excubitor::preflight {
namespace {

bool is_blank(const Json& value) {
    return !value.is_string() || lapilli::text::js_trim(value.get_ref<const std::string&>()).empty();
}

/** resolveServiceInfisical: config.enc's service map, else the catalog's own. */
std::optional<Json> infisical_of(const Json& service, secrets::ConfigStore& config) {
    if (auto mapped = config.service_infisical(fields::text_or_empty(service, "code"))) return mapped;
    const Json* own = fields::member(service, "infisical");
    return own == nullptr ? std::nullopt : std::optional<Json>(*own);
}

/** What a binding's state means for the start; nullopt when the value can be used. */
std::optional<std::string> binding_problem(vault::BoundState state, bool required) {
    switch (state) {
        case vault::BoundState::usable: return std::nullopt;
        case vault::BoundState::blank:
            return required ? std::optional<std::string>("登録された値が空か、使えない文字を含む") : std::nullopt;
        case vault::BoundState::unregistered: return "紐付いているが、値が登録されていない";
        case vault::BoundState::undecryptable: return "登録された値を今の鍵で復号できない";
        case vault::BoundState::locked: return "Vault の鍵を読めないので、値を開けない";
    }
    return "状態が分からない";
}

struct Bindings {
    vault::BindingInspection vault;
    std::map<std::string, vault::BoundName> by_name;
    /** The rest of the values come from the source peer, which is not asked. */
    bool from_peer = false;
};

/** vault.*: the bound names themselves; nullopt when the Vault could not be read. */
std::optional<Bindings> check_bindings(const std::string& code, const process::EnvRequirements& needs,
                                       const EnvSources& sources, Checks& out) {
    Bindings bindings;
    try {
        bindings.vault = sources.vault.inspect(code);
    } catch (const std::exception&) {
        out.push_back({"vault.binding", Status::fail, "", "Vault の文書を読めない (excubitor の self.vault を参照)"});
        return std::nullopt;
    }
    if (bindings.vault.ambiguous) {
        out.push_back({"vault.binding", Status::fail, "", "複数のプロジェクトの Vault に紐付いている"});
    }
    const std::set<std::string> required(needs.keys.begin(), needs.keys.end());
    bool locked = false;
    for (const auto& bound : bindings.vault.names) {
        bindings.by_name.emplace(bound.name, bound);
        // The start never opens these from the Vault.
        if (needs.fixed.contains(bound.name) || needs.ephemeral.contains(bound.name)) continue;
        locked = locked || bound.state == vault::BoundState::locked;
        const auto problem = binding_problem(bound.state, required.contains(bound.name));
        out.push_back({"vault.binding", problem ? Status::fail : Status::ok, bound.name,
                       problem.value_or("登録済みで、開ける")});
    }
    if (locked) out.push_back({"vault.key", Status::fail, "", "Vault の鍵を読めない"});

    if (!bindings.vault.local && bindings.vault.has_peer && code != "cernere") {
        if (platform::asks_source_peer() && !needs.bootstrap) {
            bindings.from_peer = true;
            out.push_back({"vault.binding", Status::unknown, "", "値は取得元のピアが持つ。検査では照会しない"});
        } else {
            out.push_back({"vault.binding", Status::fail, "", "この構成では取得元のピアから値を受け取れない"});
        }
    }
    return bindings;
}

void check_required(const process::EnvRequirements& needs, const Json& policies, const Bindings& bindings, Checks& out) {
    std::set<std::string> seen;
    for (const std::string& name : needs.keys) {
        if (!seen.insert(name).second) continue;
        if (needs.fixed.contains(name)) {
            const bool blank = is_blank(needs.fixed.at(name));
            out.push_back({"env.required", blank ? Status::fail : Status::ok, name,
                           blank ? "catalog の値が空" : "catalog の公開設定にある"});
            continue;
        }
        if (needs.ephemeral.contains(name)) {
            if (policies.contains(name)) {
                out.push_back({"env.ephemeral", Status::warn, name, "Concordia からの起動でだけ渡る。手動の起動では不足になる"});
            } else {
                out.push_back({"env.required", Status::fail, name, "短命資格の名前なので、Vault や catalog では満たせない"});
            }
            continue;
        }
        const auto bound = bindings.by_name.find(name);
        if (bound != bindings.by_name.end()) {
            const auto problem = binding_problem(bound->second.state, true);
            out.push_back({"env.required", problem ? Status::fail : Status::ok, name, problem.value_or("Vault にある")});
        } else if (needs.defaults.contains(name)) {
            out.push_back({"env.required", Status::ok, name, "catalog か Excubitor の公開設定にある"});
        } else if (bindings.from_peer) {
            out.push_back({"env.required", Status::unknown, name, "取得元のピアにあるかは確認していない"});
        } else {
            out.push_back({"env.required", Status::fail, name,
                           needs.refused.contains(name) ? "Vault に紐付いておらず、公開設定の値としても受け付けられない形"
                                                        : "Vault に紐付いていない"});
        }
    }
}

} // namespace

void check_env(const Json& service, const EnvSources& sources, Checks& out) {
    const std::string code = fields::text_or_empty(service, "code");
    if (code == local_redis::code) return;  // It is started with an empty environment.
    try {
        (void)sources.config.service_runtime_config(code);
        out.push_back({"config.runtime", Status::ok, "", "サービス別の設定を読める"});
    } catch (const std::exception&) {
        out.push_back({"config.runtime", Status::fail, "", "暗号化設定のサービス別の設定が正しくない"});
    }

    const Json configured = with_public_settings(service, sources, out);
    const auto infisical = infisical_of(configured, sources.config);
    process::EnvRequirements needs;
    try {
        needs = process::env_requirements(configured, infisical, sources.provided);
    } catch (const std::exception&) {
        out.push_back({"env.required", Status::fail, "", "必須の環境変数の宣言を受け付けられない"});
        return;
    }
    const auto bindings = check_bindings(code, needs, sources, out);
    if (!bindings) return;
    check_required(needs, configured.value("ephemeral_env", Json::object()), *bindings, out);

    const Json* inject = infisical ? fields::member(*infisical, "inject") : nullptr;
    if (inject != nullptr && secrets::js_truthy(*inject) && bindings->vault.names.empty() && !bindings->from_peer) {
        out.push_back({"vault.binding", Status::fail, "", "旧方式の注入が指定されているが、Vault に紐付けが無い"});
    }
    if (fields::member(configured, "cernere_launch_credentials") != nullptr) {
        out.push_back({"launch.credential", Status::warn, "", "起動の直前に Cernere から取る。事前には確かめない"});
    }
}

} // namespace excubitor::preflight
