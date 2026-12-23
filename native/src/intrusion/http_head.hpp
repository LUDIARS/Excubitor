// The head of a request or an answer as Node's http module gives it to the proxy (IncomingMessage#headers): names in lower case,
// a repeated field joined to one, except for those that may stand only once, whose first value counts. Values are the bytes that
// came in.
#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace excubitor::intrusion {

using HeaderFields = std::vector<std::pair<std::string, std::string>>;

class HttpHead {
public:
    HttpHead() = default;
    /** Every field of the message, in order. */
    explicit HttpHead(const HeaderFields& raw);

    /** Null when there is none. */
    [[nodiscard]] const std::string* find(std::string_view name) const;
    /** As text, one character a byte (what Node makes of it); "" when there is none. */
    [[nodiscard]] std::string text(std::string_view name) const;
    /** How often the message had the field. */
    [[nodiscard]] int given(std::string_view name) const;
    void set(const std::string& name, const std::string& value);
    void erase(std::string_view name);
    /** "name: value" lines with their line ends; set-cookie once a cookie. */
    [[nodiscard]] std::string lines() const;

private:
    HeaderFields fields_;
    std::vector<std::string> names_;
};

/** Each byte as the character of that number, in UTF-8. */
std::string from_latin1(std::string_view bytes);
/** At least one of the fields with something in it. What it says is not looked at. */
bool has_any_header(const std::vector<std::string>& names, const HttpHead& head);

} // namespace excubitor::intrusion
