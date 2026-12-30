// Domain: shared-primitives
// Reading one field of a JSON object whose shape is not certain (a catalog service, a DB snapshot,
// another process's answer): a missing or differently typed field reads as "not there".
#pragma once

#include <lapilli/json.hpp>

#include <optional>
#include <string>
#include <string_view>

namespace excubitor::fields {

inline const lapilli::Json* member(const lapilli::Json& value, const char* key) {
    if (!value.is_object()) return nullptr;
    const auto found = value.find(key);
    return found == value.end() || found->is_null() ? nullptr : &*found;
}

inline std::optional<std::string> text(const lapilli::Json& value, const char* key) {
    const auto* field = member(value, key);
    return field != nullptr && field->is_string() ? std::optional<std::string>(field->get<std::string>()) : std::nullopt;
}

/** The text, or "" (JavaScript's falsy string and a missing one look the same). */
inline std::string text_or_empty(const lapilli::Json& value, const char* key) { return text(value, key).value_or(""); }

inline std::optional<double> number(const lapilli::Json& value, const char* key) {
    const auto* field = member(value, key);
    return field != nullptr && field->is_number() ? std::optional<double>(field->get<double>()) : std::nullopt;
}

inline std::optional<bool> boolean(const lapilli::Json& value, const char* key) {
    const auto* field = member(value, key);
    return field != nullptr && field->is_boolean() ? std::optional<bool>(field->get<bool>()) : std::nullopt;
}

inline bool is_true(const lapilli::Json& value, const char* key) { return boolean(value, key).value_or(false); }

/** The array, or an empty one. */
inline const lapilli::Json& list(const lapilli::Json& value, const char* key) {
    static const lapilli::Json kEmpty = lapilli::Json::array();
    const auto* field = member(value, key);
    return field != nullptr && field->is_array() ? *field : kEmpty;
}

/** An optional as JSON (null when unset). */
template <typename Value>
lapilli::Json or_null(const std::optional<Value>& value) {
    return value ? lapilli::Json(*value) : lapilli::Json(nullptr);
}

} // namespace excubitor::fields
