#include "catalog/zod.hpp"

#include <lapilli/js_math.hpp>
#include <lapilli/text.hpp>

#include <cmath>
#include <set>

namespace excubitor::zod {

void Context::issue(const std::string& message) {
    if (first_) return;
    std::string where;
    for (const std::string& segment : path_) {
        if (!where.empty()) where += ".";
        where += segment;
    }
    first_ = where.empty() ? message : where + ": " + message;
}

namespace {

class StringSchema final : public Schema {
public:
    explicit StringSchema(StringRules rules) : rules_(std::move(rules)) {
        if (rules_.pattern) regex_.emplace(*rules_.pattern, std::regex::ECMAScript);
        // MSVC lets ^ and $ stand at every line break; a pattern for the whole text is matched as one.
        whole_ = rules_.pattern && rules_.pattern->starts_with('^') && rules_.pattern->ends_with('$');
    }
    Outcome parse(const Json* input, Json& output, Context& context) const override {
        if (input == nullptr || !input->is_string()) {
            context.issue("Expected string");
            return Outcome::invalid;
        }
        const std::string& given = input->get_ref<const std::string&>();
        const std::string text = rules_.trim ? lapilli::text::js_trim(given) : given;
        const std::size_t length = lapilli::text::js_length(text);
        if ((rules_.min && length < *rules_.min) || (rules_.max && length > *rules_.max)) {
            context.issue("String length out of range");
            return Outcome::invalid;
        }
        if (regex_ && !(whole_ ? std::regex_match(text, *regex_) : std::regex_search(text, *regex_))) {
            context.issue("Invalid");
            return Outcome::invalid;
        }
        output = rules_.to_upper ? lapilli::text::ascii_upper(text) : text;
        return Outcome::value;
    }

private:
    StringRules rules_;
    std::optional<std::regex> regex_;
    bool whole_ = false;
};

class NumberSchema final : public Schema {
public:
    explicit NumberSchema(NumberRules rules) : rules_(rules) {}
    Outcome parse(const Json* input, Json& output, Context& context) const override {
        if (input == nullptr || !input->is_number()) {
            context.issue("Expected number");
            return Outcome::invalid;
        }
        const double value = lapilli::json::js_number_value(*input);
        if (std::isnan(value)) {
            context.issue("Expected number, received nan");
            return Outcome::invalid;
        }
        const bool bad = (rules_.integer && !lapilli::js_math::js_is_integer(value)) || (rules_.positive && !(value > 0))
                         || (rules_.nonnegative && !(value >= 0)) || (rules_.min && value < *rules_.min)
                         || (rules_.max && value > *rules_.max);
        if (bad) {
            context.issue("Number out of range");
            return Outcome::invalid;
        }
        output = *input;
        return Outcome::value;
    }

private:
    NumberRules rules_;
};

class BooleanSchema final : public Schema {
public:
    Outcome parse(const Json* input, Json& output, Context& context) const override {
        if (input == nullptr || !input->is_boolean()) {
            context.issue("Expected boolean");
            return Outcome::invalid;
        }
        output = *input;
        return Outcome::value;
    }
};

class EnumSchema final : public Schema {
public:
    explicit EnumSchema(std::vector<std::string> values) : values_(std::move(values)) {}
    Outcome parse(const Json* input, Json& output, Context& context) const override {
        if (input != nullptr && input->is_string()) {
            for (const std::string& value : values_) {
                if (*input == value) {
                    output = *input;
                    return Outcome::value;
                }
            }
        }
        context.issue("Invalid enum value");
        return Outcome::invalid;
    }

private:
    std::vector<std::string> values_;
};

class ArraySchema final : public Schema {
public:
    ArraySchema(SchemaPtr item, std::optional<std::size_t> min, std::optional<std::size_t> max) : item_(std::move(item)), min_(min), max_(max) {}
    Outcome parse(const Json* input, Json& output, Context& context) const override {
        if (input == nullptr || !input->is_array()) {
            context.issue("Expected array");
            return Outcome::invalid;
        }
        if (min_ && input->size() < *min_) {
            context.issue("Array too short");
            return Outcome::invalid;
        }
        if (max_ && input->size() > *max_) {
            context.issue("Array too long");
            return Outcome::invalid;
        }
        Json out = Json::array();
        bool ok = true;
        for (std::size_t i = 0; i < input->size(); ++i) {
            context.push(std::to_string(i));
            Json item;
            const Outcome outcome = item_->parse(&(*input)[i], item, context);
            context.pop();
            // zod keeps an undefined element (only z.unknown()/optional can yield one) as null in JSON.
            if (outcome == Outcome::invalid) ok = false;
            out.push_back(outcome == Outcome::value ? std::move(item) : Json());
        }
        if (!ok) return Outcome::invalid;
        output = std::move(out);
        return Outcome::value;
    }

private:
    SchemaPtr item_;
    std::optional<std::size_t> min_;
    std::optional<std::size_t> max_;
};

bool is_plain_object(const Json* input) { return input != nullptr && input->is_object(); }

class RecordSchema final : public Schema {
public:
    explicit RecordSchema(SchemaPtr value) : value_(std::move(value)) {}
    Outcome parse(const Json* input, Json& output, Context& context) const override {
        if (!is_plain_object(input)) {
            context.issue("Expected object");
            return Outcome::invalid;
        }
        Json out = Json::object();
        bool ok = true;
        for (const auto& [key, item] : input->items()) {
            context.push(key);
            Json parsed;
            const Outcome outcome = value_->parse(&item, parsed, context);
            context.pop();
            if (outcome == Outcome::invalid) ok = false;
            if (outcome == Outcome::value) out[key] = std::move(parsed);
        }
        if (!ok) return Outcome::invalid;
        output = std::move(out);
        return Outcome::value;
    }

private:
    SchemaPtr value_;
};

class ObjectSchema final : public Schema {
public:
    ObjectSchema(std::vector<std::pair<std::string, SchemaPtr>> fields, bool strict)
        : fields_(std::move(fields)), strict_(strict) {}
    Outcome parse(const Json* input, Json& output, Context& context) const override {
        if (!is_plain_object(input)) {
            context.issue("Expected object");
            return Outcome::invalid;
        }
        Json out = Json::object();
        bool ok = true;
        for (const auto& [key, schema] : fields_) {
            const auto found = input->find(key);
            const Json* value = found == input->end() ? nullptr : &*found;
            context.push(key);
            Json parsed;
            const Outcome outcome = schema->parse(value, parsed, context);
            context.pop();
            if (outcome == Outcome::invalid) ok = false;
            if (outcome == Outcome::value) out[key] = std::move(parsed);
        }
        if (strict_) {
            std::set<std::string> known;
            for (const auto& field : fields_) known.insert(field.first);
            for (const auto& [key, unused] : input->items()) {
                (void)unused;
                if (known.count(key) == 0) {
                    context.issue("Unrecognized key: " + key);
                    ok = false;
                }
            }
        }
        if (!ok) return Outcome::invalid;
        output = std::move(out);
        return Outcome::value;
    }

private:
    std::vector<std::pair<std::string, SchemaPtr>> fields_;
    bool strict_;
};

class OptionalSchema final : public Schema {
public:
    explicit OptionalSchema(SchemaPtr inner) : inner_(std::move(inner)) {}
    Outcome parse(const Json* input, Json& output, Context& context) const override {
        if (input == nullptr) return Outcome::absent;
        return inner_->parse(input, output, context);
    }

private:
    SchemaPtr inner_;
};

class DefaultSchema final : public Schema {
public:
    DefaultSchema(SchemaPtr inner, Json value) : inner_(std::move(inner)), value_(std::move(value)) {}
    Outcome parse(const Json* input, Json& output, Context& context) const override {
        return inner_->parse(input == nullptr ? &value_ : input, output, context);
    }

private:
    SchemaPtr inner_;
    Json value_;
};

class NullableSchema final : public Schema {
public:
    explicit NullableSchema(SchemaPtr inner) : inner_(std::move(inner)) {}
    Outcome parse(const Json* input, Json& output, Context& context) const override {
        if (input != nullptr && input->is_null()) {
            output = nullptr;
            return Outcome::value;
        }
        return inner_->parse(input, output, context);
    }

private:
    SchemaPtr inner_;
};

class UnionSchema final : public Schema {
public:
    explicit UnionSchema(std::vector<SchemaPtr> options) : options_(std::move(options)) {}
    Outcome parse(const Json* input, Json& output, Context& context) const override {
        for (const SchemaPtr& option : options_) {
            Context scratch;
            Json parsed;
            const Outcome outcome = option->parse(input, parsed, scratch);
            if (outcome != Outcome::invalid) {
                output = std::move(parsed);
                return outcome;
            }
        }
        context.issue("Invalid input");
        return Outcome::invalid;
    }

private:
    std::vector<SchemaPtr> options_;
};

class RefinedSchema final : public Schema {
public:
    RefinedSchema(SchemaPtr inner, std::function<bool(const Json&)> accepts, std::string message)
        : inner_(std::move(inner)), accepts_(std::move(accepts)), message_(std::move(message)) {}
    Outcome parse(const Json* input, Json& output, Context& context) const override {
        const Outcome outcome = inner_->parse(input, output, context);
        if (outcome != Outcome::value || accepts_(output)) return outcome;
        context.issue(message_);
        return Outcome::invalid;
    }

private:
    SchemaPtr inner_;
    std::function<bool(const Json&)> accepts_;
    std::string message_;
};

class UnknownSchema final : public Schema {
public:
    Outcome parse(const Json* input, Json& output, Context&) const override {
        if (input == nullptr) return Outcome::absent;
        output = *input;
        return Outcome::value;
    }
};

} // namespace

SchemaPtr string(StringRules rules) { return std::make_shared<StringSchema>(std::move(rules)); }
SchemaPtr number(NumberRules rules) { return std::make_shared<NumberSchema>(rules); }
SchemaPtr boolean() { return std::make_shared<BooleanSchema>(); }
SchemaPtr enumeration(std::vector<std::string> values) { return std::make_shared<EnumSchema>(std::move(values)); }
SchemaPtr array(SchemaPtr item, std::optional<std::size_t> min, std::optional<std::size_t> max) {
    return std::make_shared<ArraySchema>(std::move(item), min, max);
}
SchemaPtr refined(SchemaPtr inner, std::function<bool(const Json&)> accepts, std::string message) {
    return std::make_shared<RefinedSchema>(std::move(inner), std::move(accepts), std::move(message));
}
SchemaPtr record(SchemaPtr value) { return std::make_shared<RecordSchema>(std::move(value)); }
SchemaPtr object(std::vector<std::pair<std::string, SchemaPtr>> fields, bool strict) {
    return std::make_shared<ObjectSchema>(std::move(fields), strict);
}
SchemaPtr optional(SchemaPtr inner) { return std::make_shared<OptionalSchema>(std::move(inner)); }
SchemaPtr with_default(SchemaPtr inner, Json value) {
    return std::make_shared<DefaultSchema>(std::move(inner), std::move(value));
}
SchemaPtr nullable(SchemaPtr inner) { return std::make_shared<NullableSchema>(std::move(inner)); }
SchemaPtr union_of(std::vector<SchemaPtr> options) { return std::make_shared<UnionSchema>(std::move(options)); }
SchemaPtr unknown() { return std::make_shared<UnknownSchema>(); }

std::optional<Json> safe_parse(const Schema& schema, const Json& value, Context& context) {
    Json output;
    if (schema.parse(&value, output, context) != Outcome::value) return std::nullopt;
    return output;
}

} // namespace excubitor::zod
