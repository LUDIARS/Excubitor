// Domain: viewer
#include "viewer/rewrite.hpp"
#include "common/number_text.hpp"

#include <lapilli/text.hpp>

#include <algorithm>
#include <functional>
#include <initializer_list>
#include <optional>
#include <utility>
#include <vector>

namespace excubitor::viewer {
namespace {

using std::string;
using std::string_view;
constexpr auto npos = string_view::npos;

bool is_space(char c) { return c == ' ' || (c >= '\t' && c <= '\r'); }
bool is_word(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'; }
char lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; }

std::size_t skip_spaces(string_view text, std::size_t at) {
    while (at < text.size() && is_space(text[at])) ++at;
    return at;
}
/** Without regard to case; `word` is in lower case. */
bool stands_at(string_view text, std::size_t at, string_view word) {
    return at <= text.size() && text.size() - at >= word.size() &&
           std::equal(word.begin(), word.end(), text.begin() + static_cast<std::ptrdiff_t>(at), [](char wanted, char given) { return wanted == lower(given); });
}
/** \b */
bool at_word_edge(string_view text, std::size_t at) {
    const bool before = at > 0 && is_word(text[at - 1]);
    const bool after = at < text.size() && is_word(text[at]);
    return before != after;
}

/** name = "value", as views into the tag it was found in. */
struct AttributeView {
    std::size_t begin = 0;
    std::size_t end = 0;
    /** The name and the '=' as they were written. */
    string_view name;
    string_view lead;
    char quote = '"';
    string_view value;
};

std::optional<AttributeView> attribute_at(string_view tag, std::size_t at, std::initializer_list<string_view> names) {
    if (!at_word_edge(tag, at)) return std::nullopt;
    for (const string_view name : names) {
        if (!stands_at(tag, at, name)) continue;
        std::size_t next = skip_spaces(tag, at + name.size());
        if (next >= tag.size() || tag[next] != '=') continue;
        next = skip_spaces(tag, next + 1);
        if (next >= tag.size() || (tag[next] != '"' && tag[next] != '\'')) continue;
        // The value ends at the first such quote, and within its line.
        const char stops[] = {tag[next], '\n', '\r', '\0'};
        const std::size_t end = tag.find_first_of(string_view(stops, 3), next + 1);
        if (end == npos || tag[end] != tag[next]) continue;
        return AttributeView{at, end + 1, tag.substr(at, name.size()), tag.substr(at, next - at), tag[next], tag.substr(next + 1, end - next - 1)};
    }
    return std::nullopt;
}

using Changed = std::function<string(const AttributeView&)>;

string replace_attributes(string_view tag, std::initializer_list<string_view> names, const Changed& change, bool only_first = false) {
    string out;
    std::size_t done = 0;
    for (std::size_t at = 0; at < tag.size();) {
        const auto found = attribute_at(tag, at, names);
        if (!found) {
            ++at;
            continue;
        }
        out.append(tag.substr(done, at - done)).append(change(*found));
        done = at = found->end;
        if (only_first) break;
    }
    return out.append(tag.substr(done));
}

bool has_attribute(string_view tag, string_view name, string_view value) {
    for (std::size_t at = 0; at < tag.size(); ++at) {
        const auto found = attribute_at(tag, at, {name});
        if (found && lapilli::text::ascii_lower(found->value) == value) return true;
    }
    return false;
}

string quoted(string_view lead, char quote, const string& value) { return string(lead) + quote + value + quote; }

string escape_attribute(string_view value) {
    string out;
    for (const char c : value) {
        if (c == '&') out += "&amp;";
        else if (c == '"') out += "&quot;";
        else if (c == '<') out += "&lt;";
        else out += c;
    }
    return out;
}

/** A policy that also lets scripts with the nonce run. */
string allow_nonce(const string& policy, const string& nonce) {
    std::vector<string> directives;
    for (const string& part : lapilli::text::js_split(policy, ";")) {
        string directive = lapilli::text::js_trim(part);
        if (!directive.empty()) directives.push_back(std::move(directive));
    }
    const auto begins = [&directives](const char* name) {
        return std::find_if(directives.begin(), directives.end(), [name](const string& directive) { return directive.starts_with(name); });
    };
    if (const auto fallback = begins("default-src "); begins("script-src ") == directives.end() && fallback != directives.end()) {
        directives.push_back("script-src" + fallback->substr(sizeof("default-src") - 1));
    }
    string out;
    for (string directive : directives) {
        for (const string_view name : {string_view("script-src-elem"), string_view("script-src")}) {
            if (!directive.starts_with(name) || directive.size() <= name.size() || !is_space(directive[name.size()])) continue;
            constexpr string_view kNone = "'none'";
            for (std::size_t at = directive.find(kNone); at != string::npos; at = directive.find(kNone, at + 1)) {
                const std::size_t end = at + kNone.size();
                if (is_space(directive[at - 1]) && (end == directive.size() || is_space(directive[end]))) directive.erase(at-- - 1, kNone.size() + 1);
            }
            directive += " 'nonce-" + nonce + "'";
            break;
        }
        out += (out.empty() ? "" : "; ") + directive;
    }
    return out;
}

string rewrite_tag(string_view tag, const Target& target, const string& nonce) {
    string out = replace_attributes(tag, {"src", "href", "action", "poster"}, [&target](const AttributeView& found) {
        return quoted(string(found.name) + "=", found.quote, viewer_url(string(found.value), target));
    });
    out = replace_attributes(out, {"style"}, [&target](const AttributeView& found) { return quoted("style=", found.quote, rewrite_css(found.value, target)); });
    if (!stands_at(out, 0, "<meta") || !at_word_edge(out, 5)) return out;
    // Without a Referer the service's own requests would look like another one's (isolation).
    if (has_attribute(out, "name", "referrer")) {
        out = replace_attributes(out, {"content"}, [](const AttributeView& found) { return quoted(found.lead, found.quote, "same-origin"); }, true);
    }
    if (has_attribute(out, "http-equiv", "content-security-policy")) {
        out = replace_attributes(out, {"content"}, [&nonce](const AttributeView& found) { return quoted(found.lead, found.quote, allow_nonce(string(found.value), nonce)); }, true);
    }
    return out;
}

struct Span {
    std::size_t begin = 0;
    std::size_t end = 0;
};

/** After the closing quote, or the end of the text. */
std::size_t string_end(string_view text, std::size_t start) {
    for (std::size_t at = start + 1; at < text.size(); ++at) {
        if (text[at] == '\\') ++at;
        else if (text[at] == text[start]) return at + 1;
    }
    return text.size();
}

/** Past spaces and comments. */
std::size_t skip_trivia(string_view text, std::size_t at) {
    while (true) {
        at = skip_spaces(text, at);
        if (text.substr(at).starts_with("//")) {
            at = text.find('\n', at + 2);
            if (at == npos) return text.size();
        } else if (text.substr(at).starts_with("/*")) {
            const std::size_t end = text.find("*/", at + 2);
            at = end == npos ? text.size() : end + 2;
        } else {
            return at;
        }
    }
}

std::optional<Span> quoted_span(string_view text, std::size_t start) {
    if (start >= text.size() || (text[start] != '"' && text[start] != '\'')) return std::nullopt;
    const std::size_t end = string_end(text, start);
    return end > start + 1 && text[end - 1] == text[start] ? std::optional(Span{start + 1, end - 1}) : std::nullopt;
}

bool begins_name(char c) { return is_word(c) ? c < '0' || c > '9' : c == '$'; }

string_view name_at(string_view text, std::size_t at) {
    if (at >= text.size() || !begins_name(text[at])) return {};
    std::size_t end = at + 1;
    while (end < text.size() && (is_word(text[end]) || text[end] == '$')) ++end;
    return text.substr(at, end - at);
}

std::optional<Span> from_specifier(string_view text, std::size_t at) {
    while (at < text.size() && text[at] != ';') {
        at = skip_trivia(text, at);
        if (at < text.size() && (text[at] == '"' || text[at] == '\'' || text[at] == '`')) {
            at = string_end(text, at);
            continue;
        }
        const string_view name = name_at(text, at);
        if (name.empty()) {
            ++at;
            continue;
        }
        at += name.size();
        if (name == "from") return quoted_span(text, skip_trivia(text, at));
    }
    return std::nullopt;
}

/** <name ...> with \b after the name; `end` is past its '>'. */
std::optional<Span> open_tag(string_view text, std::size_t from, string_view name) {
    for (std::size_t at = text.find('<', from); at != npos; at = text.find('<', at + 1)) {
        if (!stands_at(text, at + 1, name) || !at_word_edge(text, at + 1 + name.size())) continue;
        const std::size_t end = text.find('>', at);
        if (end == npos) return std::nullopt;
        return Span{at, end + 1};
    }
    return std::nullopt;
}

/** </name  > */
std::optional<Span> close_tag(string_view text, std::size_t from, string_view name) {
    for (std::size_t at = text.find("</", from); at != npos; at = text.find("</", at + 2)) {
        if (!stands_at(text, at + 2, name)) continue;
        const std::size_t end = skip_spaces(text, at + 2 + name.size());
        if (end < text.size() && text[end] == '>') return Span{at, end + 1};
    }
    return std::nullopt;
}

/** Changes every <name ...>...</name>: `change` gets the opening tag, what is inside and the closing tag. */
string replace_blocks(string_view text, string_view name, const std::function<string(string_view open, string_view inside, string_view close)>& change) {
    string out;
    std::size_t done = 0;
    while (true) {
        const auto open = open_tag(text, done, name);
        const auto close = open ? close_tag(text, open->end, name) : std::nullopt;
        if (!close) return out.append(text.substr(done));
        out.append(text.substr(done, open->begin - done));
        out.append(change(text.substr(open->begin, open->end - open->begin), text.substr(open->end, close->begin - open->end),
                          text.substr(close->begin, close->end - close->begin)));
        done = close->end;
    }
}

/** Every <...> but <!...>. */
string replace_tags(string_view text, const std::function<string(string_view)>& change) {
    string out;
    std::size_t done = 0;
    for (std::size_t at = text.find('<'); at != npos;) {
        // One character other than '!', which may be '>' itself, then all up to a '>'.
        const std::size_t end = at + 1 < text.size() && text[at + 1] != '!' ? text.find('>', at + 2) : npos;
        if (end == npos) {
            at = text.find('<', at + 1);
            continue;
        }
        out.append(text.substr(done, at - done)).append(change(text.substr(at, end + 1 - at)));
        done = end + 1;
        at = text.find('<', done);
    }
    return out.append(text.substr(done));
}

string origins_json(const Target& target) {
    Json origins = Json::object();
    for (const auto& [origin, prefix] : target.origins) origins[origin] = prefix;
    return origins.dump();
}

} // namespace

string rewrite_css(string_view text, const Target& target) {
    string out;
    std::size_t done = 0;
    for (std::size_t at = 0; at < text.size();) {
        if (!stands_at(text, at, "url(")) {
            ++at;
            continue;
        }
        std::size_t begin = skip_spaces(text, at + 4);
        const bool in_quotes = begin < text.size() && (text[begin] == '"' || text[begin] == '\'');
        const string_view quote = in_quotes ? text.substr(begin, 1) : string_view{};
        begin += quote.size();
        std::size_t end = begin;
        while (end < text.size() && text[end] != ')' && text[end] != '"' && text[end] != '\'' && !is_space(text[end])) ++end;
        std::size_t after = end;
        if (!quote.empty()) after = after < text.size() && text[after] == quote.front() ? after + 1 : text.size();
        after = skip_spaces(text, after);
        if (end == begin || after >= text.size() || text[after] != ')') {
            ++at;
            continue;
        }
        out.append(text.substr(done, at - done)).append("url(").append(quote).append(viewer_url(string(text.substr(begin, end - begin)), target)).append(quote).append(")");
        done = at = after + 1;
    }
    return out.append(text.substr(done));
}

string rewrite_modules(string_view text, const Target& target) {
    string out;
    std::size_t done = 0;
    std::size_t at = 0;
    while (at < text.size()) {
        at = skip_trivia(text, at);
        if (at >= text.size()) break;
        if (text[at] == '"' || text[at] == '\'' || text[at] == '`') {
            at = string_end(text, at);
            continue;
        }
        const string_view keyword = name_at(text, at);
        if (keyword.empty()) {
            ++at;
            continue;
        }
        std::size_t before = at;
        while (before > 0 && is_space(text[before - 1])) --before;
        at += keyword.size();
        const bool imports = keyword == "import";
        if ((!imports && keyword != "export") || (before > 0 && text[before - 1] == '.')) continue;
        const std::size_t next = skip_trivia(text, at);
        std::optional<Span> found;
        if (imports && next < text.size() && text[next] == '(') found = quoted_span(text, skip_trivia(text, next + 1));
        else if (imports) found = quoted_span(text, next);
        if (!found && !(imports && next < text.size() && text[next] == '(')) found = from_specifier(text, next);
        if (!found || found->begin < done) continue;
        const string_view value = text.substr(found->begin, found->end - found->begin);
        if (!value.starts_with('/') || value.starts_with("//")) continue;
        out.append(text.substr(done, found->begin - done)).append(viewer_url(string(value), target));
        done = found->end;
    }
    return out.append(text.substr(done));
}

string rewrite_html(string_view text, const Target& target, HttpHead& head, const string& nonce) {
    for (const char* name : {"content-security-policy", "content-security-policy-report-only"}) {
        if (const string* policy = head.find(name); policy != nullptr && !policy->empty()) head.set(name, allow_nonce(*policy, nonce));
    }
    // A script stands aside while the tags are changed: what looks like one inside it is not.
    std::vector<string> scripts;
    const string mark = string("\0EX_VIEWER_SCRIPT_", 18);
    string html = replace_blocks(text, "script", [&](string_view open, string_view inside, string_view close) {
        // Imports of a module on the page itself pass by the viewer's scripts, as those of a module in a file do. Data and
        // classic scripts keep every character.
        scripts.push_back(has_attribute(open, "type", "module") ? rewrite_modules(inside, target) : string(inside));
        return rewrite_tag(open, target, nonce) + mark + std::to_string(scripts.size() - 1) + '\0' + string(close);
    });
    html = replace_blocks(html, "style", [&](string_view open, string_view css, string_view close) {
        return rewrite_tag(open, target, nonce) + rewrite_css(css, target) + string(close);
    });
    html = replace_tags(html, [&](string_view tag) { return rewrite_tag(tag, target, nonce); });
    const string attributes = "<script nonce=\"" + nonce + "\" data-excubitor-viewer data-prefix=\"" + escape_attribute(target.prefix) + "\" data-origins=\"" +
                              escape_attribute(origins_json(target)) + "\" src=\"/viewer/";
    const string first = attributes + "storage.js\"></script>" + attributes + "runtime.js\"></script>";
    const auto head_tag = open_tag(html, 0, "head");
    html.insert(head_tag ? head_tag->end : 0, first);

    string out;
    std::size_t done = 0;
    for (std::size_t at = html.find(mark); at != string::npos; at = html.find(mark, done)) {
        const std::size_t end = html.find('\0', at + mark.size());
        const string number = end == string::npos ? "" : html.substr(at + mark.size(), end - at - mark.size());
        if (number.empty() || number.size() > 9 || !std::all_of(number.begin(), number.end(), [](char c) { return c >= '0' && c <= '9'; })) {
            out.append(html, done, at + 1 - done);
            done = at + 1;
            continue;
        }
        const auto index = static_cast<std::size_t>(require_integer<unsigned long>(number));
        out.append(html, done, at - done).append(index < scripts.size() ? scripts[index] : "");
        done = end + 1;
    }
    return out.append(html, done, string::npos);
}

} // namespace excubitor::viewer
