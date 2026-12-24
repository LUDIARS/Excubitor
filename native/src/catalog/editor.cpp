// Domain: catalog
// @spec Excubitor の C++ 移行 (native/) / 段と完了条件
#include "catalog/editor.hpp"

#include "common/json_fields.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/text.hpp>

#include <algorithm>
#include <stdexcept>

namespace excubitor::catalog {
namespace {

std::string unquoted(const std::string& value) {
    const std::string text = lapilli::text::js_trim(value);
    if (text.size() >= 2 && (text.front() == '"' || text.front() == '\'') && text.back() == text.front()) return text.substr(1, text.size() - 2);
    return text;
}

/** /^  - code:\s*(.+?)\s*$/ */
std::optional<std::string> code_line(const std::string& line) {
    if (line.rfind("  - code:", 0) != 0) return std::nullopt;
    const std::string value = lapilli::text::js_trim(line.substr(9));
    return value.empty() ? std::nullopt : std::optional(unquoted(value));
}

bool plain_scalar(const std::string& value) {
    return !value.empty() && std::all_of(value.begin(), value.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || std::string_view("_.${}:/-").find(c) != std::string_view::npos;
    });
}

std::size_t find_key(const std::vector<std::string>& block, const std::string& key, std::size_t from) {
    for (std::size_t i = from; i < block.size(); ++i) {
        if (block[i].rfind("    " + key + ":", 0) == 0) return i;
    }
    return block.size();
}

void set_scalar(std::vector<std::string>& block, const std::string& key, const std::optional<std::string>& value) {
    const std::size_t index = find_key(block, key, 1);
    const auto at = [&block](std::size_t i) { return block.begin() + static_cast<std::ptrdiff_t>(i); };
    if (!value) {
        if (index < block.size()) block.erase(at(index));
        return;
    }
    const std::string line = "    " + key + ": " + (plain_scalar(*value) ? *value : lapilli::json::stringify(Json(*value)));
    if (index < block.size()) {
        block[index] = line;
        return;
    }
    const std::size_t after = find_key(block, key == "project_code" ? "name" : key == "subdomain" ? "project_code" : "domain", 0);
    block.insert(at(after < block.size() ? after + 1 : std::min<std::size_t>(2, block.size())), line);
}

} // namespace

std::string owned_catalog_path(const std::string& code, const FragmentContext& context) {
    const auto aggregate = read_fragment_services(context);
    std::vector<const FragmentEntry*> matches;
    for (const auto& entry : aggregate.entries) {
        if (fields::text(entry.service, "code") == code) matches.push_back(&entry);
    }
    if (matches.empty()) throw std::runtime_error("service-owned catalog not found: " + code);
    if (matches.size() > 1) throw std::runtime_error("service-owned catalog is ambiguous: " + code);
    if (!matches[0]->trusted) throw std::runtime_error("service-owned catalog is not trusted: " + code);
    return matches[0]->source;
}

std::string edit_catalog_text(const std::string& text, const std::string& code, const CatalogPatch& patch) {
    auto lines = lapilli::text::js_split(text, "\n");
    const bool crlf = text.find("\r\n") != std::string::npos;
    for (auto& line : lines) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
    }
    std::size_t start = 0;
    while (start < lines.size() && code_line(lines[start]) != code) ++start;
    if (start == lines.size()) throw std::runtime_error("service block not found in catalog: " + code);
    std::size_t end = start + 1;
    while (end < lines.size() && lines[end].rfind("  - code:", 0) != 0) ++end;
    const auto at = [&lines](std::size_t i) { return lines.begin() + static_cast<std::ptrdiff_t>(i); };
    std::vector<std::string> block(at(start), at(end));
    for (const auto& [key, value] : patch) set_scalar(block, key, value);
    lines.erase(at(start), at(end));
    lines.insert(at(start), block.begin(), block.end());
    return lapilli::text::js_join(lines, crlf ? "\r\n" : "\n");
}

Json update_service_catalog_info(const std::string& code, const CatalogPatch& patch, const FragmentContext& context) {
    const auto path = lapilli::fs::from_utf8(owned_catalog_path(code, context));
    CatalogPatch values;
    Json updated = Json::object();
    for (const auto& [key, raw] : patch) {
        const std::string value = lapilli::text::js_trim(raw.value_or(""));
        values.emplace_back(key, value.empty() ? std::nullopt : std::optional(value));
        updated[key] = fields::or_null(values.back().second);
    }
    lapilli::fs::write_file(path, edit_catalog_text(lapilli::fs::read_file_or_throw(path, 16u << 20), code, values), true);
    return updated;
}

} // namespace excubitor::catalog
