// Domain: update
// @spec Ergo package update delivery
#include "update/ergo_watch/redact.hpp"

#include "common/text_scan.hpp"

#include <lapilli/text.hpp>

#include <optional>
#include <string_view>

namespace excubitor::ergo_watch {
namespace {

using text_scan::is_space;
using text_scan::Match;
using View = std::u16string_view;
using MaybeMatch = std::optional<Match>;

bool is_hex(char16_t unit) { return text_scan::is_digit(unit) || (unit >= u'a' && unit <= u'f') || (unit >= u'A' && unit <= u'F'); }
bool is_letter(char16_t unit) { return text_scan::is_word(unit) && !text_scan::is_digit(unit) && unit != u'_'; }
bool is_letter_or_digit(char16_t unit) { return text_scan::is_word(unit) && unit != u'_'; }
/** [^\s"'<>`] */
bool in_address(char16_t unit) { return !is_space(unit) && View(u"\"'<>`").find(unit) == View::npos; }
bool not_space(char16_t unit) { return !is_space(unit); }

/** The end of token | secret | password | passwd | authorization | api[_-]?key at `at`. */
std::optional<std::size_t> secret_word(View text, std::size_t at) {
    for (const std::string_view word : {"token", "secret", "password", "passwd", "authorization", "apikey", "api_key", "api-key"}) {
        if (text_scan::stands_at(text, at, word)) return at + word.size();
    }
    return std::nullopt;
}

/** (?:[a-z0-9]+[_.-])* and a secret word: the whole of `key`. */
bool is_secret_key(View key) {
    for (std::size_t at = 0;;) {
        if (secret_word(key, at) == key.size()) return true;
        const std::size_t end = text_scan::skip_while(key, at, is_letter_or_digit);
        if (end == at || end >= key.size() || View(u"_.-").find(key[end]) == View::npos) return false;
        at = end + 1;
    }
}

/** One character of a JSON string as it is written; the position behind it. */
std::optional<std::size_t> json_character(View text, std::size_t at) {
    if (at >= text.size() || text[at] == u'"' || text[at] < 0x20) return std::nullopt;
    if (text[at] != u'\\') return at + 1;
    if (at + 1 >= text.size()) return std::nullopt;
    if (View(u"\"\\/bfnrtBFNRT").find(text[at + 1]) != View::npos) return at + 2;
    if (text[at + 1] != u'u' && text[at + 1] != u'U') return std::nullopt;
    const std::size_t end = text_scan::skip_while(text, at + 2, is_hex);
    return end >= at + 6 ? std::optional(at + 6) : std::nullopt;
}

/** "client_secret": "…" keeps the pair valid JSON. */
MaybeMatch json_pair(View text, std::size_t at) {
    if (text[at] != u'"') return std::nullopt;
    const std::size_t key_end = text.find(u'"', at + 1);
    if (key_end == View::npos || !is_secret_key(text.substr(at + 1, key_end - at - 1))) return std::nullopt;
    std::size_t next = text_scan::skip_while(text, key_end + 1, is_space);
    if (next >= text.size() || text[next] != u':') return std::nullopt;
    next = text_scan::skip_while(text, next + 1, is_space);
    if (next >= text.size() || text[next] != u'"') return std::nullopt;
    const std::size_t value = next + 1;
    if (text_scan::stands_at(text, value, "[redacted]\"")) return std::nullopt;
    std::size_t end = value;
    while (const auto after = json_character(text, end)) end = *after;
    if (end == value || end >= text.size() || text[end] != u'"') return std::nullopt;
    return Match{end + 1, std::u16string(text.substr(at, value - at)) + u"[redacted]\""};
}

MaybeMatch url(View text, std::size_t at) {
    if (!is_letter(text[at]) || !text_scan::at_boundary(text, at)) return std::nullopt;
    const std::size_t scheme = text_scan::skip_while(text, at, [](char16_t unit) { return is_letter_or_digit(unit) || unit == u'+' || unit == u'.' || unit == u'-'; });
    if (!text_scan::stands_at(text, scheme, "://")) return std::nullopt;
    const std::size_t end = text_scan::skip_while(text, scheme + 3, in_address);
    return end == scheme + 3 ? std::nullopt : MaybeMatch(Match{end, u"[url]"});
}

MaybeMatch secret_assignment(View text, std::size_t at) {
    if (!text_scan::at_boundary(text, at)) return std::nullopt;
    const auto word = secret_word(text, at);
    if (!word) return std::nullopt;
    std::size_t next = text_scan::skip_while(text, *word, is_space);
    if (next >= text.size() || (text[next] != u':' && text[next] != u'=')) return std::nullopt;
    next = text_scan::skip_while(text, next + 1, is_space);
    const std::size_t end = text_scan::skip_while(text, next, not_space);
    return end == next ? std::nullopt : MaybeMatch(Match{end, u"[redacted]"});
}

MaybeMatch bearer(View text, std::size_t at) {
    if (!text_scan::at_boundary(text, at) || !text_scan::stands_at(text, at, "bearer")) return std::nullopt;
    const std::size_t next = text_scan::skip_while(text, at + 6, is_space);
    const std::size_t end = text_scan::skip_while(text, next, not_space);
    return next == at + 6 || end == next ? std::nullopt : MaybeMatch(Match{end, u"[redacted]"});
}

/** \\server\share */
MaybeMatch unc_path(View text, std::size_t at) {
    if (!text_scan::stands_at(text, at, "\\\\")) return std::nullopt;
    const std::size_t server = text_scan::skip_while(text, at + 2, [](char16_t unit) { return !is_space(unit) && unit != u'\\'; });
    if (server == at + 2 || server >= text.size() || text[server] != u'\\') return std::nullopt;
    return Match{text_scan::skip_while(text, server + 1, in_address), u"[path]"};
}

MaybeMatch drive_path(View text, std::size_t at) {
    if (!is_letter(text[at]) || !text_scan::at_boundary(text, at) || at + 2 >= text.size() || text[at + 1] != u':') return std::nullopt;
    if (text[at + 2] != u'\\' && text[at + 2] != u'/') return std::nullopt;
    return Match{text_scan::skip_while(text, at + 3, in_address), u"[path]"};
}

MaybeMatch posix_path(View text, std::size_t at) {
    if (text[at] != u'/') return std::nullopt;
    if (at > 0 && !is_space(text[at - 1]) && View(u"(\"'`").find(text[at - 1]) == View::npos) return std::nullopt;
    for (const View root : {u"/Users/", u"/home/", u"/root/", u"/mnt/", u"/var/", u"/tmp/", u"/opt/", u"/srv/", u"/private/"}) {
        if (text.substr(at, root.size()) == root) return Match{text_scan::skip_while(text, at + root.size(), in_address), u"[path]"};
    }
    return std::nullopt;
}

MaybeMatch long_hex(View text, std::size_t at) {
    if (!text_scan::at_boundary(text, at)) return std::nullopt;
    const std::size_t end = text_scan::skip_while(text, at, is_hex);
    return end - at < 32 || !text_scan::at_boundary(text, end) ? std::nullopt : MaybeMatch(Match{end, u"[hex]"});
}

/** One after the other: each sees what the one before left. */
constexpr MaybeMatch (*kRules[])(View, std::size_t) = {json_pair, url, secret_assignment, bearer, unc_path, drive_path, posix_path, long_hex};

} // namespace

std::string redact_value(const std::string& value) {
    std::u16string out = lapilli::text::to_utf16(value);
    for (const auto rule : kRules) out = text_scan::replace_all(out, rule);
    return lapilli::text::to_utf8(out);
}

std::vector<std::string> find_secret_leaks(const std::string& text) {
    const std::u16string whole = lapilli::text::to_utf16(text);
    std::vector<std::string> leaks;
    for (const auto rule : kRules) {
        for (const auto& found : text_scan::find_all(whole, rule)) leaks.push_back(lapilli::text::to_utf8(found));
    }
    return leaks;
}

} // namespace excubitor::ergo_watch
