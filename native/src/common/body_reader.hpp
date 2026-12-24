// Domain: shared-primitives
// The request bodies the routes check with zod in Node: one object, its fields read one by one, and what
// `parsed.error.flatten()` says about the ones that are wrong ({"formErrors":[...],"fieldErrors":{...}}),
// in zod 3's words. Unknown keys are ignored unless strict() is called.
#pragma once

#include <lapilli/json.hpp>

#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace excubitor::fields {

struct TextRule {
    bool trim = false;
    std::optional<std::size_t> min = std::nullopt;
    std::optional<std::size_t> max = std::nullopt;
};

/** A `.nullable().optional()` field. */
template <typename Value>
struct Nullable {
    bool present = false;
    /** Unset with `present`: null was given. */
    std::optional<Value> value;
};

class BodyReader {
public:
    explicit BodyReader(const lapilli::Json& body);

    /** z.enum(values) */
    std::optional<std::string> choice(const std::string& key, const std::vector<std::string>& values);
    /** z.boolean() */
    std::optional<bool> boolean(const std::string& key);
    /** z.boolean().optional() */
    std::optional<bool> optional_boolean(const std::string& key);
    /** z.string() with the rule */
    std::optional<std::string> text(const std::string& key, const TextRule& rule = {});
    /** z.string().optional() */
    std::optional<std::string> optional_text(const std::string& key, const TextRule& rule = {});
    /** z.string().nullable().optional() */
    Nullable<std::string> nullable_text(const std::string& key, const TextRule& rule = {});
    /** z.number().int().optional(), with .min() and .max() */
    std::optional<double> optional_integer(const std::string& key, std::optional<double> min = std::nullopt, std::optional<double> max = std::nullopt);
    /** z.number().int().positive().optional() */
    std::optional<double> optional_positive_integer(const std::string& key);
    /** z.record(z.unknown()).nullable(): `present` is false when the key is missing or wrong. */
    Nullable<lapilli::Json> nullable_record(const std::string& key);
    /** z.record(string, number, boolean or null), and .optional() */
    std::optional<lapilli::Json> scalars(const std::string& key);
    std::optional<lapilli::Json> optional_scalars(const std::string& key);
    /** z.array(z.string()), and .optional() */
    std::optional<std::vector<std::string>> texts(const std::string& key);
    std::optional<std::vector<std::string>> optional_texts(const std::string& key);
    /** The field as it was given, or null. */
    const lapilli::Json* given(const std::string& key) const { return find(key); }
    /** The issues of an object inside this one, whose fields were read by `inner`. */
    void nested(const std::string& key, const BodyReader& inner);
    /** .strict(): only these keys. */
    void strict(const std::vector<std::string>& keys);
    /** An issue the caller found itself (a regex, a refinement). */
    void field_error(const std::string& key, const std::string& message);
    /** "Expected <type>, received ..." of the field as given; the object counts as aborted. */
    void wrong_type_of(const std::string& key, const std::string& type);
    /** The same of the object as a whole (superRefine). */
    void form_error(const std::string& message) { form_.push_back(message); }

    [[nodiscard]] bool ok() const { return form_.empty() && fields_.empty(); }
    /** A value of the wrong type: zod runs no refinement of the whole object then. */
    [[nodiscard]] bool aborted() const { return aborted_; }
    /** parsed.error.flatten() */
    [[nodiscard]] lapilli::Json flatten() const;
    /** issues.map(i => `${i.path || '(body)'}: ${i.message}`).join('; ') */
    [[nodiscard]] std::string issue_line() const;

private:
    const lapilli::Json* find(const std::string& key) const;
    void wrong_type(const std::string& key, const std::string& message);
    /** The number of an integer field; `what` tells whether it is small or large enough. */
    std::optional<double> checked_integer(const std::string& key, const std::function<std::string(double)>& refusal);
    std::optional<std::string> checked_text(const std::string& key, const lapilli::Json& value, const TextRule& rule);

    lapilli::Json body_;
    std::vector<std::string> form_;
    lapilli::Json fields_ = lapilli::Json::object();
    bool aborted_ = false;
};

/** getParsedType: "undefined" for null pointers. */
std::string zod_type(const lapilli::Json* value);

} // namespace excubitor::fields
