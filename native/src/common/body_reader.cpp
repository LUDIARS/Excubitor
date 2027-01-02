// Domain: shared-primitives
#include "common/body_reader.hpp"

#include <lapilli/js_math.hpp>
#include <lapilli/text.hpp>

#include <algorithm>

namespace excubitor::fields {
namespace {

using lapilli::Json;

std::string joined_values(const std::vector<std::string>& values, const char* separator) {
    std::string out;
    for (const auto& value : values) out += (out.empty() ? "'" : separator + std::string("'")) + value + "'";
    return out;
}

std::string expected(const std::string& type, const Json* value) {
    return value == nullptr ? "Required" : "Expected " + type + ", received " + zod_type(value);
}

} // namespace

std::string zod_type(const Json* value) {
    if (value == nullptr) return "undefined";
    if (value->is_null()) return "null";
    if (value->is_boolean()) return "boolean";
    if (value->is_number()) return "number";
    if (value->is_string()) return "string";
    if (value->is_array()) return "array";
    return "object";
}

BodyReader::BodyReader(const Json& body) : body_(body) {
    if (body_.is_object()) return;
    form_.push_back(expected("object", &body_));
    aborted_ = true;
}

const Json* BodyReader::find(const std::string& key) const {
    if (!body_.is_object()) return nullptr;
    const auto found = body_.find(key);
    return found == body_.end() ? nullptr : &*found;
}

void BodyReader::field_error(const std::string& key, const std::string& message) {
    if (!body_.is_object()) return;  // the form error says it all
    if (!fields_.contains(key)) fields_[key] = Json::array();
    fields_[key].push_back(message);
}

void BodyReader::wrong_type(const std::string& key, const std::string& message) {
    field_error(key, message);
    aborted_ = true;
}

void BodyReader::wrong_type_of(const std::string& key, const std::string& type) { wrong_type(key, expected(type, find(key))); }

void BodyReader::nested(const std::string& key, const BodyReader& inner) {
    for (const auto& field : inner.fields_.items()) {
        for (const auto& message : field.value()) field_error(key, message.get<std::string>());
    }
    for (const auto& message : inner.form_) field_error(key, message);
    aborted_ = aborted_ || inner.aborted_;
}

std::optional<std::string> BodyReader::choice(const std::string& key, const std::vector<std::string>& values) {
    const Json* value = find(key);
    if (value == nullptr || !value->is_string()) {
        wrong_type(key, expected(joined_values(values, " | "), value));
        return std::nullopt;
    }
    const auto text = value->get<std::string>();
    if (std::find(values.begin(), values.end(), text) == values.end()) {
        wrong_type(key, "Invalid enum value. Expected " + joined_values(values, " | ") + ", received '" + text + "'");
        return std::nullopt;
    }
    return text;
}

std::optional<bool> BodyReader::boolean(const std::string& key) {
    const Json* value = find(key);
    if (value != nullptr && value->is_boolean()) return value->get<bool>();
    wrong_type(key, expected("boolean", value));
    return std::nullopt;
}

std::optional<bool> BodyReader::optional_boolean(const std::string& key) {
    return find(key) == nullptr ? std::nullopt : boolean(key);
}

std::optional<std::string> BodyReader::checked_text(const std::string& key, const Json& value, const TextRule& rule) {
    if (!value.is_string()) {
        wrong_type(key, expected("string", &value));
        return std::nullopt;
    }
    std::string text = value.get<std::string>();
    if (rule.trim) text = lapilli::text::js_trim(text);
    const std::size_t length = lapilli::text::js_length(text);
    if (rule.min && length < *rule.min) field_error(key, "String must contain at least " + std::to_string(*rule.min) + " character(s)");
    if (rule.max && length > *rule.max) field_error(key, "String must contain at most " + std::to_string(*rule.max) + " character(s)");
    return text;
}

std::optional<std::string> BodyReader::text(const std::string& key, const TextRule& rule) {
    const Json* value = find(key);
    if (value != nullptr) return checked_text(key, *value, rule);
    wrong_type(key, "Required");
    return std::nullopt;
}

std::optional<std::string> BodyReader::optional_text(const std::string& key, const TextRule& rule) {
    const Json* value = find(key);
    return value == nullptr ? std::nullopt : checked_text(key, *value, rule);
}

Nullable<std::string> BodyReader::nullable_text(const std::string& key, const TextRule& rule) {
    const Json* value = find(key);
    if (value == nullptr) return {};
    if (value->is_null()) return {true, std::nullopt};
    return {true, checked_text(key, *value, rule)};
}

std::optional<double> BodyReader::checked_integer(const std::string& key, const std::function<std::string(double)>& refusal) {
    const Json* value = find(key);
    if (value == nullptr) return std::nullopt;
    if (!value->is_number()) {
        wrong_type(key, expected("number", value));
        return std::nullopt;
    }
    const double number = value->get<double>();
    const bool whole = lapilli::js_math::js_is_integer(number);
    const std::string refused = refusal(number);
    if (!whole) field_error(key, "Expected integer, received float");
    if (!refused.empty()) field_error(key, refused);
    return whole && refused.empty() ? std::optional(number) : std::nullopt;
}

std::optional<double> BodyReader::optional_integer(const std::string& key, std::optional<double> min, std::optional<double> max) {
    return checked_integer(key, [&](double number) -> std::string {
        if (min && number < *min) return "Number must be greater than or equal to " + lapilli::json::number_to_js_string(*min);
        if (max && number > *max) return "Number must be less than or equal to " + lapilli::json::number_to_js_string(*max);
        return {};
    });
}

std::optional<double> BodyReader::optional_positive_integer(const std::string& key) {
    return checked_integer(key, [](double number) { return number > 0 ? std::string() : std::string("Number must be greater than 0"); });
}

Nullable<Json> BodyReader::nullable_record(const std::string& key) {
    const Json* value = find(key);
    if (value != nullptr && value->is_null()) return {true, std::nullopt};
    if (value != nullptr && value->is_object()) return {true, *value};
    wrong_type(key, expected("object", value));
    return {};
}

std::optional<Json> BodyReader::scalars(const std::string& key) {
    const Json* value = find(key);
    if (value == nullptr || !value->is_object()) {
        wrong_type(key, expected("object", value));
        return std::nullopt;
    }
    for (const auto& item : value->items()) {
        if (item.value().is_structured()) field_error(key, "Invalid input");
    }
    return *value;
}

std::optional<Json> BodyReader::optional_scalars(const std::string& key) { return find(key) == nullptr ? std::nullopt : scalars(key); }

std::optional<std::vector<std::string>> BodyReader::texts(const std::string& key) {
    const Json* value = find(key);
    if (value == nullptr || !value->is_array()) {
        wrong_type(key, expected("array", value));
        return std::nullopt;
    }
    std::vector<std::string> out;
    for (const Json& item : *value) {
        if (item.is_string()) out.push_back(item.get<std::string>());
        else wrong_type(key, expected("string", &item));
    }
    return out;
}

std::optional<std::vector<std::string>> BodyReader::optional_texts(const std::string& key) {
    return find(key) == nullptr ? std::nullopt : texts(key);
}

void BodyReader::strict(const std::vector<std::string>& keys) {
    if (!body_.is_object()) return;
    std::vector<std::string> unknown;
    for (const auto& item : body_.items()) {
        if (std::find(keys.begin(), keys.end(), item.key()) == keys.end()) unknown.push_back(item.key());
    }
    if (!unknown.empty()) form_.push_back("Unrecognized key(s) in object: " + joined_values(unknown, ", "));
}

Json BodyReader::flatten() const {
    Json out = Json::object();
    out["formErrors"] = form_;
    out["fieldErrors"] = fields_;
    return out;
}

std::string BodyReader::issue_line() const {
    std::string out;
    const auto add = [&out](const std::string& path, const std::string& message) { out += (out.empty() ? "" : "; ") + path + ": " + message; };
    for (const auto& field : fields_.items()) {
        for (const auto& message : field.value()) add(field.key(), message.get<std::string>());
    }
    for (const auto& message : form_) add("(body)", message);
    return out;
}

} // namespace excubitor::fields
