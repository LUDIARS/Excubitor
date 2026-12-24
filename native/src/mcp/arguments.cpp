// Domain: mcp-server
// @spec Excubitor の C++ 移行 (native/) / 段6a で変えたもの
#include "mcp/arguments.hpp"

#include <lapilli/text.hpp>

#include <cmath>
#include <optional>
#include <regex>
#include <utility>

namespace excubitor::mcp {
namespace {

std::string type_of(const Json* value) {
    if (value == nullptr) return "undefined";
    if (value->is_null()) return "null";
    if (value->is_array()) return "array";
    if (value->is_object()) return "object";
    if (value->is_string()) return "string";
    if (value->is_boolean()) return "boolean";
    return "number";
}

class Checker {
public:
    Checker(const Json& root, std::vector<std::string>& problems) : root_(root), problems_(problems) {}

    /** The parsed value; nullopt when it is refused (the problems say why). */
    std::optional<Json> check(const Json& written, const Json& value, const std::string& path) {
        const Json& schema = resolved(written);
        if (schema.contains("enum")) return one_of(schema["enum"], value, path);
        const Json& type = schema["type"];
        if (type.is_array()) {
            if (value.is_null()) return value;
            return typed("boolean", value.is_boolean(), value, path);
        }
        const std::string name = type.get<std::string>();
        if (name == "boolean") return typed(name, value.is_boolean(), value, path);
        if (name == "string") return text(schema, value, path);
        if (name == "integer") return integer(schema, value, path);
        if (name == "array") return list(schema, value, path);
        return object(schema, value, path);
    }

    std::optional<Json> object(const Json& schema, const Json& value, const std::string& path) {
        if (!value.is_object()) return refuse("Expected object, received " + type_of(&value), path);
        const std::size_t before = problems_.size();
        Json out = Json::object();
        if (!schema.contains("properties")) {
            for (const auto& [key, item] : value.items()) {
                if (auto parsed = check(schema["additionalProperties"], item, inside(path, key))) out[key] = std::move(*parsed);
            }
        } else {
            const Json none = Json::array();
            const Json& required = schema.contains("required") ? schema["required"] : none;
            const Json& properties = schema["properties"];
            for (const auto& [key, field] : properties.items()) {
                if (!value.contains(key)) {
                    if (is_in(required, key)) refuse("Required", inside(path, key));
                    else if (resolved(field).contains("default")) out[key] = resolved(field)["default"];
                    continue;
                }
                if (auto parsed = check(field, value[key], inside(path, key))) out[key] = std::move(*parsed);
            }
        }
        if (problems_.size() != before) return std::nullopt;
        return out;
    }

private:
    const Json& root_;
    std::vector<std::string>& problems_;

    static std::string inside(const std::string& path, const std::string& key) { return path.empty() ? key : path + "." + key; }

    static bool is_in(const Json& list, const std::string& word) {
        for (const Json& item : list) {
            if (item == word) return true;
        }
        return false;
    }

    const Json& resolved(const Json& schema) const {
        if (!schema.contains("$ref")) return schema;
        return root_.at(Json::json_pointer(schema["$ref"].get<std::string>().substr(1)));
    }

    std::nullopt_t refuse(const std::string& problem, const std::string& path) {
        problems_.push_back(path.empty() ? problem : problem + " at " + path);
        return std::nullopt;
    }

    std::optional<Json> typed(const std::string& name, bool fits, const Json& value, const std::string& path) {
        if (!fits) return refuse("Expected " + name + ", received " + type_of(&value), path);
        return value;
    }

    std::optional<Json> one_of(const Json& words, const Json& value, const std::string& path) {
        std::string expected;
        for (const Json& word : words) expected += (expected.empty() ? "'" : " | '") + word.get<std::string>() + "'";
        if (!value.is_string()) return refuse("Expected " + expected + ", received " + type_of(&value), path);
        const std::string given = value.get<std::string>();
        if (!is_in(words, given)) return refuse("Invalid enum value. Expected " + expected + ", received '" + given + "'", path);
        return value;
    }

    std::optional<Json> text(const Json& schema, const Json& value, const std::string& path) {
        if (!value.is_string()) return typed("string", false, value, path);
        const std::size_t before = problems_.size();
        const std::string given = value.get<std::string>();
        const std::size_t length = lapilli::text::to_utf16(given).size();
        if (schema.contains("minLength") && length < schema["minLength"].get<std::size_t>()) {
            refuse("String must contain at least " + std::to_string(schema["minLength"].get<std::size_t>()) + " character(s)", path);
        }
        if (schema.contains("maxLength") && length > schema["maxLength"].get<std::size_t>()) {
            refuse("String must contain at most " + std::to_string(schema["maxLength"].get<std::size_t>()) + " character(s)", path);
        }
        // Every pattern here is ^...$ with a length of its own, so a long text never reaches the regex.
        if (schema.contains("pattern") && (given.size() > 256 || !std::regex_match(given, std::regex(schema["pattern"].get<std::string>())))) {
            refuse("Invalid", path);
        }
        if (schema.contains("format")) {
            const bool uuid = schema["format"] == "uuid";
            if (uuid ? !is_uuid(given) : !is_offset_datetime(given)) refuse(uuid ? "Invalid uuid" : "Invalid datetime", path);
        }
        if (problems_.size() != before) return std::nullopt;
        return value;
    }

    std::optional<Json> integer(const Json& schema, const Json& value, const std::string& path) {
        if (!value.is_number()) return typed("number", false, value, path);
        const std::size_t before = problems_.size();
        const double given = lapilli::json::js_number_value(value);
        if (std::trunc(given) != given) refuse("Expected integer, received float", path);
        const auto limit = [&schema](const char* key) { return static_cast<double>(schema[key].get<long long>()); };
        const auto shown = [](double number) { return lapilli::json::number_to_js_string(number); };
        if (schema.contains("exclusiveMinimum") && given <= limit("exclusiveMinimum")) {
            refuse("Number must be greater than " + shown(limit("exclusiveMinimum")), path);
        }
        if (schema.contains("minimum") && given < limit("minimum")) {
            refuse("Number must be greater than or equal to " + shown(limit("minimum")), path);
        }
        if (schema.contains("maximum") && given > limit("maximum")) {
            refuse("Number must be less than or equal to " + shown(limit("maximum")), path);
        }
        if (problems_.size() != before) return std::nullopt;
        return value;
    }

    std::optional<Json> list(const Json& schema, const Json& value, const std::string& path) {
        if (!value.is_array()) return typed("array", false, value, path);
        const std::size_t before = problems_.size();
        Json out = Json::array();
        for (std::size_t i = 0; i < value.size(); ++i) {
            if (auto parsed = check(schema["items"], value[i], path + "[" + std::to_string(i) + "]")) out.push_back(std::move(*parsed));
        }
        if (problems_.size() != before) return std::nullopt;
        return out;
    }
};

bool digits(const std::string& text, std::size_t at, std::size_t count) {
    for (std::size_t i = at; i < at + count; ++i) {
        if (i >= text.size() || text[i] < '0' || text[i] > '9') return false;
    }
    return true;
}

int two(const std::string& text, std::size_t at) { return (text[at] - '0') * 10 + (text[at + 1] - '0'); }

} // namespace

std::string CheckedArguments::message() const {
    std::string all;
    for (const std::string& problem : problems) all += (all.empty() ? "" : "\n") + problem;
    return all;
}

CheckedArguments check_arguments(const Json& schema, const Json* given) {
    CheckedArguments checked;
    if (given == nullptr) {
        // A tool without arguments is checked by zod 4, whose words differ.
        checked.problems.push_back(schema["properties"].empty() ? "Invalid input: expected object, received undefined" : "Required");
        return checked;
    }
    if (auto parsed = Checker(schema, checked.problems).object(schema, *given, "")) checked.values = std::move(*parsed);
    return checked;
}

bool is_uuid(const std::string& text) {
    if (text.size() != 36) return false;
    for (std::size_t i = 0; i < text.size(); ++i) {
        const bool dash = i == 8 || i == 13 || i == 18 || i == 23;
        const char c = text[i];
        const bool hex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
        if (dash ? c != '-' : !hex) return false;
    }
    return true;
}

bool is_offset_datetime(const std::string& text) {
    // YYYY-MM-DDTHH:MM[:SS[.fraction]](Z|+HH:MM|+HHMM)
    if (text.size() < 17 || !digits(text, 0, 4) || text[4] != '-' || !digits(text, 5, 2) || text[7] != '-' || !digits(text, 8, 2) || text[10] != 'T' ||
        !digits(text, 11, 2) || text[13] != ':' || !digits(text, 14, 2)) {
        return false;
    }
    const int year = two(text, 0) * 100 + two(text, 2);
    const int month = two(text, 5);
    const int day = two(text, 8);
    const bool leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
    const int days = month == 2 ? (leap ? 29 : 28) : (month == 4 || month == 6 || month == 9 || month == 11) ? 30 : 31;
    if (month < 1 || month > 12 || day < 1 || day > days || two(text, 11) > 23 || two(text, 14) > 59) return false;
    std::size_t at = 16;
    if (text[at] == ':') {
        if (!digits(text, at + 1, 2) || two(text, at + 1) > 59) return false;
        at += 3;
        if (at < text.size() && text[at] == '.') {
            const std::size_t start = ++at;
            while (digits(text, at, 1)) ++at;
            if (at == start) return false;
        }
    }
    const std::string zone = text.substr(at);
    if (zone == "Z") return true;
    if (zone.size() < 5 || (zone[0] != '+' && zone[0] != '-') || !digits(zone, 1, 2)) return false;
    return zone.size() == 5 ? digits(zone, 3, 2) : zone.size() == 6 && zone[3] == ':' && digits(zone, 4, 2);
}

} // namespace excubitor::mcp
