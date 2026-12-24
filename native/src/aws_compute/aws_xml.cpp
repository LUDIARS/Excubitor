// Domain: compute
#include "aws_compute/aws_xml.hpp"
#include "common/number_text.hpp"

#include <boost/regex.hpp>
#include <lapilli/text.hpp>

#include <algorithm>
#include <stdexcept>

namespace excubitor::aws_compute {
namespace {

constexpr std::size_t kMaxDepth = 32;

std::string encoded(unsigned long code) {
    std::string out;
    if (code < 0x80) out += static_cast<char>(code);
    else if (code < 0x800) {
        out += static_cast<char>(0xc0 | (code >> 6));
        out += static_cast<char>(0x80 | (code & 0x3f));
    } else if (code < 0x10000) {
        out += static_cast<char>(0xe0 | (code >> 12));
        out += static_cast<char>(0x80 | ((code >> 6) & 0x3f));
        out += static_cast<char>(0x80 | (code & 0x3f));
    } else {
        out += static_cast<char>(0xf0 | (code >> 18));
        out += static_cast<char>(0x80 | ((code >> 12) & 0x3f));
        out += static_cast<char>(0x80 | ((code >> 6) & 0x3f));
        out += static_cast<char>(0x80 | (code & 0x3f));
    }
    return out;
}

std::string entity(const std::string& name) {
    if (name == "amp") return "&";
    if (name == "lt") return "<";
    if (name == "gt") return ">";
    if (name == "apos") return "'";
    if (name == "quot") return "\"";
    const bool hexadecimal = name.rfind("#x", 0) == 0;
    const std::string digits = name.empty() || name[0] != '#' ? std::string() : name.substr(hexadecimal ? 2 : 1);
    const char* const allowed = hexadecimal ? "0123456789abcdefABCDEF" : "0123456789";
    if (digits.empty() || digits.size() > (hexadecimal ? 6u : 7u) || digits.find_first_not_of(allowed) != std::string::npos) {
        throw std::runtime_error("invalid_aws_xml_entity");
    }
    const unsigned long code = require_integer<unsigned long>(digits, hexadecimal ? 16 : 10);
    const bool control = code < 0x20 && code != 9 && code != 10 && code != 13;
    if (control || code > 0x10ffff || (code >= 0xd800 && code <= 0xdfff) || code == 0xfffe || code == 0xffff) throw std::runtime_error("invalid_aws_xml_character");
    return encoded(code);
}

std::string decoded(const std::string& text) {
    std::string out;
    for (std::size_t i = 0; i < text.size(); ++i) {
        const auto byte = static_cast<unsigned char>(text[i]);
        if (byte < 0x20 && byte != 9 && byte != 10 && byte != 13) throw std::runtime_error("invalid_aws_xml_character");
        if (byte == 0xef && (text.compare(i, 3, "\xef\xbf\xbe") == 0 || text.compare(i, 3, "\xef\xbf\xbf") == 0)) throw std::runtime_error("invalid_aws_xml_character");
        if (byte != '&') {
            out += text[i];
            continue;
        }
        const std::size_t end = text.find(';', i);
        if (end == std::string::npos) throw std::runtime_error("invalid_aws_xml_entity");
        out += entity(text.substr(i + 1, end - i - 1));
        i = end;
    }
    return out;
}

/** An element that is open, by the path of child numbers from the root. */
struct Open {
    std::string name;
    std::vector<std::size_t> path;
};

XmlElement& at(XmlElement& root, const std::vector<std::size_t>& path) {
    XmlElement* element = &root;
    for (const std::size_t index : path) element = &element->children[index];
    return *element;
}

} // namespace

XmlElement parse_aws_xml(const std::string& body) {
    static const boost::regex kTag(
        R"(<([A-Za-z_][A-Za-z0-9_.:-]*)(?:[ \t\r\n]+[A-Za-z_][A-Za-z0-9_.:-]*\s*=\s*(?:"[^"<]*"|'[^'<]*'))*\s*(/?)>|</([A-Za-z_][A-Za-z0-9_.:-]*)\s*>)");
    static const boost::regex kDeclaration(
        R"(<\?xml\s+version\s*=\s*(['"])1\.0\1(?:\s+encoding\s*=\s*(['"])UTF-8\2)?(?:\s+standalone\s*=\s*(['"])(?:yes|no)\3)?\s*\?>)", boost::regex::perl | boost::regex::icase);
    const auto here = boost::match_default | boost::match_continuous;
    auto position = body.begin();
    if (body.rfind("\xef\xbb\xbf", 0) == 0) position += 3;
    boost::smatch match;
    if (boost::regex_search(position, body.end(), match, kDeclaration, here)) position = match[0].second;

    std::optional<XmlElement> root;
    std::vector<Open> open;
    while (position != body.end()) {
        if (*position != '<') {
            const auto end = std::find(position, body.end(), '<');
            const std::string text(position, end);
            if (!open.empty()) at(*root, open.back().path).value += decoded(text);
            else if (!lapilli::text::js_trim(text).empty()) throw std::runtime_error("invalid_aws_xml_text");
            position = end;
            continue;
        }
        if (!boost::regex_search(position, body.end(), match, kTag, here)) throw std::runtime_error("invalid_aws_xml_markup");
        position = match[0].second;
        if (!match[1].matched) {
            if (open.empty() || open.back().name != match[3].str()) throw std::runtime_error("invalid_aws_xml_close");
            open.pop_back();
            continue;
        }
        if (open.size() >= kMaxDepth) throw std::runtime_error("aws_xml_depth");
        const std::string name = match[1].str();
        XmlElement element;
        element.name = name.substr(name.rfind(':') + 1);
        std::vector<std::size_t> path;
        if (!open.empty()) {
            path = open.back().path;
            XmlElement& parent = at(*root, path);
            path.push_back(parent.children.size());
            parent.children.push_back(std::move(element));
        } else if (root) throw std::runtime_error("aws_xml_multiple_roots");
        else root = std::move(element);
        if (match[2].length() == 0) open.push_back({name, std::move(path)});
    }
    if (!root || !open.empty()) throw std::runtime_error("incomplete_aws_xml");
    return std::move(*root);
}

const XmlElement* child(const XmlElement* element, const std::string& name) {
    if (element == nullptr) return nullptr;
    for (const XmlElement& item : element->children) {
        if (item.name == name) return &item;
    }
    return nullptr;
}

std::optional<std::string> value(const XmlElement* element, const std::string& name) {
    const XmlElement* found = child(element, name);
    return found ? std::optional<std::string>(lapilli::text::js_trim(found->value)) : std::nullopt;
}

std::vector<const XmlElement*> items(const XmlElement* element, const std::string& name) {
    std::vector<const XmlElement*> found;
    if (const XmlElement* list = child(element, name)) {
        for (const XmlElement& item : list->children) {
            if (item.name == "item") found.push_back(&item);
        }
    }
    return found;
}

} // namespace excubitor::aws_compute
