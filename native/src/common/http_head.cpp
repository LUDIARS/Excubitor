// Domain: shared-primitives
#include "common/http_head.hpp"

#include <lapilli/text.hpp>

#include <algorithm>
#include <array>

namespace excubitor {
namespace {

/** The first one counts (matchKnownFields in Node's _http_incoming.js). */
bool stands_once(std::string_view name) {
    static constexpr std::array<std::string_view, 18> kOnce = {
        "age",  "authorization",     "content-length",      "content-type",  "etag",     "expires",      "from",                "host",       "if-modified-since",
        "if-unmodified-since", "last-modified", "location", "max-forwards", "proxy-authorization", "referer", "retry-after", "server", "user-agent"};
    return std::find(kOnce.begin(), kOnce.end(), name) != kOnce.end();
}

} // namespace

HttpHead::HttpHead(const HeaderFields& raw) {
    for (const auto& [given_name, value] : raw) {
        const std::string name = lapilli::text::ascii_lower(given_name);
        names_.push_back(name);
        const auto old = std::find_if(fields_.begin(), fields_.end(), [&name](const auto& field) { return field.first == name; });
        if (old == fields_.end() || name == "set-cookie") fields_.emplace_back(name, value);
        else if (!stands_once(name)) old->second += (name == "cookie" ? "; " : ", ") + value;
    }
}

const std::string* HttpHead::find(std::string_view name) const {
    const auto found = std::find_if(fields_.begin(), fields_.end(), [name](const auto& field) { return field.first == name; });
    return found == fields_.end() ? nullptr : &found->second;
}

std::string HttpHead::text(std::string_view name) const {
    const std::string* value = find(name);
    return value == nullptr ? "" : from_latin1(*value);
}

int HttpHead::given(std::string_view name) const { return static_cast<int>(std::count(names_.begin(), names_.end(), name)); }

void HttpHead::set(const std::string& name, const std::string& value) {
    const auto found = std::find_if(fields_.begin(), fields_.end(), [&name](const auto& field) { return field.first == name; });
    if (found == fields_.end()) fields_.emplace_back(name, value);
    else found->second = value;
}

void HttpHead::erase(std::string_view name) {
    std::erase_if(fields_, [name](const auto& field) { return field.first == name; });
}

std::string HttpHead::lines() const {
    std::string out;
    for (const auto& [name, value] : fields_) out += name + ": " + value + "\r\n";
    return out;
}

std::string from_latin1(std::string_view bytes) {
    std::string out;
    out.reserve(bytes.size());
    for (const char c : bytes) {
        const auto code = static_cast<unsigned char>(c);
        if (code < 0x80) {
            out += c;
        } else {
            out += static_cast<char>(0xc0 | code >> 6);
            out += static_cast<char>(0x80 | (code & 0x3f));
        }
    }
    return out;
}

bool has_any_header(const std::vector<std::string>& names, const HttpHead& head) {
    return std::any_of(names.begin(), names.end(), [&head](const std::string& name) { return !lapilli::text::js_trim(head.text(name)).empty(); });
}

} // namespace excubitor
