// Domain: catalog
// The subset of zod 3 the catalog schemas use, with zod's output rules:
//   - object: keys in schema order; unknown keys stripped (strict: refused); an absent optional key
//     stays absent; .default(v) fills an absent key and parses v through the inner schema
//   - union: the first option that accepts
//   - number: any JavaScript number but NaN; int / positive / min / max checks
//   - string: min / max in UTF-16 units, ECMAScript regex, optional upper-case transform
// Validation only says accept / refuse plus the first problem for the log; the exact zod issue
// text is not reproduced (the Node version only logs it).
#pragma once

#include <lapilli/json.hpp>

#include <functional>
#include <memory>
#include <optional>
#include <regex>
#include <string>
#include <utility>
#include <vector>

namespace excubitor::zod {

using Json = lapilli::Json;

enum class Outcome { value, absent, invalid };

class Context {
public:
    void push(std::string segment) { path_.push_back(std::move(segment)); }
    void pop() { path_.pop_back(); }
    void issue(const std::string& message);
    /** "path.to.field: message" of the first problem. */
    [[nodiscard]] const std::optional<std::string>& first_issue() const { return first_; }
    /** The path of every problem, in zod's order ("" for the value itself). */
    [[nodiscard]] const std::vector<std::string>& issue_paths() const { return paths_; }

private:
    std::vector<std::string> path_;
    std::optional<std::string> first_;
    std::vector<std::string> paths_;
};

class Schema {
public:
    virtual ~Schema() = default;
    /** `input` is nullptr for undefined (an absent key). */
    virtual Outcome parse(const Json* input, Json& output, Context& context) const = 0;
};

using SchemaPtr = std::shared_ptr<const Schema>;

struct StringRules {
    std::optional<std::size_t> min = std::nullopt;
    std::optional<std::size_t> max = std::nullopt;
    std::optional<std::string> pattern = std::nullopt;
    bool to_upper = false;
    /** .trim() ahead of the other rules */
    bool trim = false;
};

struct NumberRules {
    bool integer = false;
    bool positive = false;
    bool nonnegative = false;
    std::optional<double> min = std::nullopt;
    std::optional<double> max = std::nullopt;
};

SchemaPtr string(StringRules rules = {});
SchemaPtr number(NumberRules rules = {});
SchemaPtr boolean();
SchemaPtr enumeration(std::vector<std::string> values);
SchemaPtr array(SchemaPtr item, std::optional<std::size_t> min = std::nullopt, std::optional<std::size_t> max = std::nullopt);
/** .refine(accepts, message): asked about the parsed value. */
SchemaPtr refined(SchemaPtr inner, std::function<bool(const Json&)> accepts, std::string message);
/** z.record(value): string keys. */
SchemaPtr record(SchemaPtr value);
SchemaPtr object(std::vector<std::pair<std::string, SchemaPtr>> fields, bool strict = false);
SchemaPtr optional(SchemaPtr inner);
SchemaPtr with_default(SchemaPtr inner, Json value);
/** inner.catch(value): the value itself where inner refuses, or finds nothing. */
SchemaPtr with_catch(SchemaPtr inner, Json value);
SchemaPtr nullable(SchemaPtr inner);
SchemaPtr union_of(std::vector<SchemaPtr> options);
/** z.discriminatedUnion(key, options): the option whose name stands under `key`. */
SchemaPtr discriminated(std::string key, std::vector<std::pair<std::string, SchemaPtr>> options);
SchemaPtr unknown();

/** schema.safeParse(value): the output, or nullopt with `context` holding the first issue. */
std::optional<Json> safe_parse(const Schema& schema, const Json& value, Context& context);

} // namespace excubitor::zod
