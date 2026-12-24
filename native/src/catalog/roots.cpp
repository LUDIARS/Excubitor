// Domain: catalog
// @spec Excubitor の C++ 移行 (native/) / 段と完了条件
#include "catalog/roots.hpp"

#include "common/node_path.hpp"

#include <lapilli/text.hpp>

namespace excubitor::catalog {

namespace {

void replace_all(std::string& text, std::string_view token, const std::string& value) {
    std::size_t at = 0;
    while ((at = text.find(token, at)) != std::string::npos) {
        text.replace(at, token.size(), value);
        at += value.size();
    }
}

} // namespace

std::string ars_root(const env::Reader& env, const std::string& cwd) {
    std::optional<std::string> configured = env.get("EXCUBITOR_ARS_ROOT");
    if (!configured) configured = env.get("LUDIARS_ROOT");
    const std::string trimmed = lapilli::text::js_trim(configured.value_or(""));
    const std::string base = trimmed.empty() ? node_path::dirname(node_path::resolve(cwd)) : trimmed;
    return node_path::forward_slashes(base);
}

std::string interpolate_roots(std::string_view text, const std::string& ars_root, const std::string& domain_root) {
    std::string out(text);
    replace_all(out, "${ARS_ROOT}", ars_root);
    replace_all(out, "${DOMAIN_ROOT}", domain_root);
    return out;
}

} // namespace excubitor::catalog
