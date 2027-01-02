// Domain: catalog
#include "catalog/yaml_js.hpp"

#include "common/js_object.hpp"

#include <lapilli/text.hpp>
#include <yaml-cpp/yaml.h>

#include <cmath>
#include <cstdlib>
#include <limits>
#include <regex>
#include <set>
#include <string>

namespace excubitor::catalog {

namespace {

constexpr const char* kTagStr = "tag:yaml.org,2002:str";
constexpr const char* kTagInt = "tag:yaml.org,2002:int";
constexpr const char* kTagFloat = "tag:yaml.org,2002:float";
constexpr const char* kTagBool = "tag:yaml.org,2002:bool";
constexpr const char* kTagNull = "tag:yaml.org,2002:null";
constexpr const char* kTagSeq = "tag:yaml.org,2002:seq";
constexpr const char* kTagMap = "tag:yaml.org,2002:map";
constexpr const char* kTagTimestamp = "tag:yaml.org,2002:timestamp";

bool is_dec(char c) { return c >= '0' && c <= '9'; }
bool is_oct(char c) { return c >= '0' && c <= '7'; }
bool is_hex(char c) { return is_dec(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }

bool resolve_null(const std::string& s) { return s.empty() || s == "~" || s == "null" || s == "Null" || s == "NULL"; }

std::optional<bool> resolve_bool(const std::string& s) {
    if (s == "true" || s == "True" || s == "TRUE") return true;
    if (s == "false" || s == "False" || s == "FALSE") return false;
    return std::nullopt;
}

double parse_radix(std::string_view digits, int radix) {
    double value = 0;
    for (char c : digits) {
        const int d = is_dec(c) ? c - '0' : (c | 0x20) - 'a' + 10;
        value = value * radix + d;
    }
    return value;
}

/** js-yaml parseYamlInteger (sign, then 0b / 0x / 0o or decimal through parseInt). */
double parse_int(const std::string& data) {
    std::string_view value = data;
    double sign = 1;
    if (!value.empty() && (value[0] == '-' || value[0] == '+')) {
        if (value[0] == '-') sign = -1;
        value.remove_prefix(1);
    }
    if (value == "0") return 0;
    if (value.size() > 1 && value[0] == '0') {
        if (value[1] == 'b') return sign * parse_radix(value.substr(2), 2);
        if (value[1] == 'x') return sign * parse_radix(value.substr(2), 16);
        if (value[1] == 'o') return sign * parse_radix(value.substr(2), 8);
    }
    return sign * std::strtod(std::string(value).c_str(), nullptr);
}

/** js-yaml 4.3 resolveYamlInteger: digits only (no '_'), and the value must be finite. */
bool resolve_int(const std::string& data) {
    const std::size_t max = data.size();
    if (max == 0) return false;
    std::size_t index = 0;
    char ch = data[index];
    if (ch == '-' || ch == '+') ch = ++index < max ? data[index] : '\0';
    bool has_digits = false;
    if (ch == '0') {
        if (index + 1 == max) return true;
        ch = data[++index];
        auto prefixed = [&](bool (*digit)(char)) {
            for (++index; index < max; ++index) {
                if (!digit(data[index])) return false;
                has_digits = true;
            }
            return has_digits && std::isfinite(parse_int(data));
        };
        if (ch == 'b') return prefixed([](char c) { return c == '0' || c == '1'; });
        if (ch == 'x') return prefixed(is_hex);
        if (ch == 'o') return prefixed(is_oct);
    }
    for (; index < max; ++index) {
        if (!is_dec(data[index])) return false;
        has_digits = true;
    }
    return has_digits && std::isfinite(parse_int(data));
}

bool is_float_special(const std::string& data) {
    static const std::regex kSpecial(R"(^(?:[-+]?[.](?:inf|Inf|INF)|[.](?:nan|NaN|NAN))$)");
    return std::regex_match(data, kSpecial);
}

/** js-yaml 4.3 resolveYamlFloat: the pattern, then a finite parseFloat or .inf / .nan. */
bool resolve_float(const std::string& data) {
    static const std::regex kFloat(
        R"(^(?:[-+]?(?:[0-9]+)(?:[.][0-9]*)?(?:[eE][-+]?[0-9]+)?|[.][0-9]+(?:[eE][-+]?[0-9]+)?|[-+]?[.](?:inf|Inf|INF)|[.](?:nan|NaN|NAN))$)");
    if (!std::regex_match(data, kFloat)) return false;
    return std::isfinite(std::strtod(data.c_str(), nullptr)) || is_float_special(data);
}

double construct_float(const std::string& data) {
    std::string value = lapilli::text::ascii_lower(data);
    const double sign = !value.empty() && value[0] == '-' ? -1 : 1;
    if (!value.empty() && (value[0] == '-' || value[0] == '+')) value.erase(0, 1);
    if (value == ".inf") return sign * std::numeric_limits<double>::infinity();
    if (value == ".nan") return std::numeric_limits<double>::quiet_NaN();
    return sign * std::strtod(value.c_str(), nullptr);
}

bool resolve_timestamp(const std::string& data) {
    static const std::regex kDate(R"(^[0-9][0-9][0-9][0-9]-[0-9][0-9]-[0-9][0-9]$)");
    static const std::regex kTimestamp(
        R"(^[0-9][0-9][0-9][0-9]-[0-9][0-9]?-[0-9][0-9]?(?:[Tt]|[ \t]+)[0-9][0-9]?:[0-9][0-9]:[0-9][0-9](?:\.[0-9]*)?(?:[ \t]*(?:Z|[-+][0-9][0-9]?(?::[0-9][0-9])?))?$)");
    return std::regex_match(data, kDate) || std::regex_match(data, kTimestamp);
}

Json date_marker() { return Json::binary({}); }

[[noreturn]] void fail(const YAML::Node& node, const std::string& message) {
    const YAML::Mark mark = node.Mark();
    throw YamlError(message + " (" + std::to_string(mark.line + 1) + ":" + std::to_string(mark.column + 1) + ")");
}

Json explicit_scalar(const YAML::Node& node, const std::string& tag, const std::string& text) {
    if (tag == kTagStr) return text;
    if (tag == kTagInt && resolve_int(text)) return parse_int(text);
    if (tag == kTagFloat && resolve_float(text)) return construct_float(text);
    if (tag == kTagBool) {
        if (auto value = resolve_bool(text)) return *value;
    }
    if (tag == kTagNull && resolve_null(text)) return nullptr;
    if (tag == kTagTimestamp && resolve_timestamp(text)) return date_marker();
    fail(node, "cannot resolve a node with !<" + tag + "> explicit tag");
}

/** String(value) for a mapping key. */
std::string key_string(const Json& key) {
    if (key.is_string()) return key.get<std::string>();
    if (key.is_null()) return "null";
    if (key.is_boolean()) return key.get<bool>() ? "true" : "false";
    if (key.is_number()) return lapilli::json::number_to_js_string(lapilli::json::js_number_value(key));
    if (key.is_array()) {
        std::string out;
        for (std::size_t i = 0; i < key.size(); ++i) {
            if (i > 0) out += ",";
            if (!key[i].is_null()) out += key_string(key[i]);
        }
        return out;
    }
    if (key.is_binary()) return "Invalid Date";
    return "[object Object]";
}

Json convert(const YAML::Node& node);

void merge_into(Json& destination, const Json& source, std::set<std::string>& overridable, const YAML::Node& at) {
    if (!source.is_object()) fail(at, "cannot merge mappings; the provided source object is unacceptable");
    for (const auto& [key, value] : source.items()) {
        if (destination.contains(key)) continue;
        destination[key] = value;
        overridable.insert(key);
    }
}

Json convert_map(const YAML::Node& node) {
    Json out = Json::object();
    std::set<std::string> overridable;
    for (auto it = node.begin(); it != node.end(); ++it) {
        // yaml-cpp's arrow proxy expires at the semicolon. Keep the pair alive.
        const auto entry = *it;
        const YAML::Node& key_node = entry.first;
        const YAML::Node& value_node = entry.second;
        if (key_node.IsScalar() && key_node.Tag() == "?" && key_node.Scalar() == "<<") {
            const Json source = convert(value_node);
            if (source.is_array()) {
                for (const Json& item : source) merge_into(out, item, overridable, value_node);
            } else {
                merge_into(out, source, overridable, value_node);
            }
            continue;
        }
        const std::string key = key_string(convert(key_node));
        if (out.contains(key) && overridable.count(key) == 0) fail(key_node, "duplicated mapping key");
        out[key] = convert(value_node);
        overridable.erase(key);
    }
    return out;
}

Json convert(const YAML::Node& node) {
    const std::string& tag = node.Tag();
    switch (node.Type()) {
    case YAML::NodeType::Null:
    case YAML::NodeType::Undefined:
        if (tag == kTagStr) return "";
        return nullptr;
    case YAML::NodeType::Scalar: {
        const std::string& text = node.Scalar();
        if (tag == "!" ) return text;  // quoted or block scalar
        if (tag != "?" && !tag.empty()) return explicit_scalar(node, tag, text);
        return resolve_plain_scalar(text);
    }
    case YAML::NodeType::Sequence: {
        if (tag != "?" && tag != "!" && !tag.empty() && tag != kTagSeq) fail(node, "unknown tag !<" + tag + ">");
        Json out = Json::array();
        for (const YAML::Node& item : node) out.push_back(convert(item));
        return out;
    }
    case YAML::NodeType::Map:
        if (tag != "?" && tag != "!" && !tag.empty() && tag != kTagMap) fail(node, "unknown tag !<" + tag + ">");
        return convert_map(node);
    }
    return nullptr;
}

} // namespace

Json resolve_plain_scalar(const std::string& text) {
    if (resolve_null(text)) return nullptr;
    if (auto value = resolve_bool(text)) return *value;
    if (resolve_int(text)) return parse_int(text);
    if (resolve_float(text)) return construct_float(text);
    if (resolve_timestamp(text)) return date_marker();
    return text;
}

std::optional<Json> load_yaml(std::string_view text) {
    std::vector<YAML::Node> documents;
    try {
        documents = YAML::LoadAll(std::string(text));
    } catch (const YAML::Exception& error) {
        throw YamlError(error.what());
    }
    if (documents.empty()) return std::nullopt;
    if (documents.size() > 1) throw YamlError("expected a single document in the stream, but found more");
    Json value;
    try {
        value = convert(documents.front());
    } catch (const YAML::Exception& error) {
        throw YamlError(error.what());
    }
    js::order_keys(value);
    return value;
}

} // namespace excubitor::catalog
