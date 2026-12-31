// Domain: secrets
// Vault::inspect(): which names a service is bound to and whether each would open. Names and states
// only; the value is opened in memory to authenticate it and wiped before the next one.
// @spec spec/feature/startup-preflight.md
#include "vault/vault.hpp"

#include <lapilli/crypto.hpp>
#include <lapilli/text.hpp>

#include <algorithm>
#include <stdexcept>

namespace excubitor::vault {
namespace {

bool has_names(const Json& lists, const std::string& code) {
    const auto found = lists.find(code);
    return found != lists.end() && !found->empty();
}

BoundState state_of(const std::string* key, const std::string& aad, const Json& entry) {
    if (key == nullptr) return BoundState::locked;
    std::string plain;
    try {
        plain = open_value(*key, aad, entry.at("sealed"));
    } catch (const std::exception&) {
        return BoundState::undecryptable;
    }
    const bool usable = plain.find('\0') == std::string::npos && !lapilli::text::js_trim(plain).empty();
    lapilli::crypto::cleanse(plain);
    return usable ? BoundState::usable : BoundState::blank;
}

} // namespace

BindingInspection Vault::inspect(const std::string& code) const {
    BindingInspection out;
    const VaultDoc shared = read();
    out.has_peer = shared.source_peer_id.has_value() && !shared.source_peer_id->empty();

    const std::string* key = nullptr;
    try {
        key = &key_->get();
    } catch (const std::exception&) {
        // Reported per name as `locked`: an unregistered name is still told apart.
    }
    const auto add = [&](const Vault& owner, const VaultDoc& doc, const Json& names, const char* source) {
        for (const Json& item : names) {
            const std::string name = item.get<std::string>();
            const auto entry = doc.entries.find(name);
            const BoundName state{name, entry == doc.entries.end() ? BoundState::unregistered
                                                                   : state_of(key, owner.aad(name), *entry),
                                  source};
            const auto known = std::find_if(out.names.begin(), out.names.end(),
                                            [&name](const BoundName& other) { return other.name == name; });
            // A project binding wins over the shared one, also when it has no value.
            if (known == out.names.end()) out.names.push_back(state);
            else *known = state;
        }
    };

    std::vector<std::string> projects;
    for (const std::string& id : project_ids()) {
        if (has_names(project(id).read().bindings, code)) projects.push_back(id);
    }
    out.ambiguous = projects.size() > 1;
    out.local = has_names(shared.bindings, code) || !projects.empty();
    if (!out.local) {
        if (has_names(shared.overrides, code)) add(*this, shared, shared.overrides.at(code), "override");
        return out;
    }
    if (has_names(shared.bindings, code)) add(*this, shared, shared.bindings.at(code), "shared");
    for (const std::string& id : projects) {
        const Vault owner = project(id);
        const VaultDoc doc = owner.read();
        add(owner, doc, doc.bindings.at(code), "project");
    }
    return out;
}

} // namespace excubitor::vault
