// Domain: shared-primitives
#include "common/js_object.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace excubitor::js {

namespace {

/** ASCII in the order Node (ICU) sorts it; a letter pair shares one primary weight. */
constexpr std::string_view kAsciiOrder =
    " _-,;:!?.'\"()[]{}@*/\\&#%`^+<=>|~$0123456789"
    "aAbBcCdDeEfFgGhHiIjJkKlLmMnNoOpPqQrRsStTuUvVwWxXyYzZ";

struct Weights {
    std::array<std::uint32_t, 128> primary{};
    std::array<std::uint8_t, 128> tertiary{};
};

const Weights& ascii_weights() {
    static const Weights weights = [] {
        Weights w;
        std::uint32_t next = 1;
        for (std::size_t i = 0; i < kAsciiOrder.size(); ++i) {
            const auto c = static_cast<unsigned char>(kAsciiOrder[i]);
            const bool upper = c >= 'A' && c <= 'Z';
            if (upper) {
                w.primary[c] = w.primary[c - 'A' + 'a'];
                w.tertiary[c] = 1;
            } else {
                w.primary[c] = next++;
            }
        }
        return w;
    }();
    return weights;
}

/** Next code point of UTF-8 text (invalid bytes count as themselves). */
std::uint32_t next_code_point(std::string_view text, std::size_t& i) {
    const auto lead = static_cast<unsigned char>(text[i]);
    std::size_t length = lead < 0x80 ? 1 : (lead >> 5) == 0x6 ? 2 : (lead >> 4) == 0xE ? 3 : (lead >> 3) == 0x1E ? 4 : 1;
    if (i + length > text.size()) length = 1;
    std::uint32_t cp = length == 1 ? lead : length == 2 ? (lead & 0x1Fu) : length == 3 ? (lead & 0x0Fu) : (lead & 0x07u);
    for (std::size_t k = 1; k < length; ++k) cp = (cp << 6) | (static_cast<unsigned char>(text[i + k]) & 0x3Fu);
    i += length;
    return cp;
}

struct Key {
    std::vector<std::uint32_t> primary;
    std::vector<std::uint8_t> tertiary;
};

Key collation_key(std::string_view text) {
    const Weights& w = ascii_weights();
    Key key;
    for (std::size_t i = 0; i < text.size();) {
        const std::uint32_t cp = next_code_point(text, i);
        if (cp < 128) {
            if (w.primary[cp] == 0) continue;  // control characters are ignorable
            key.primary.push_back(w.primary[cp]);
            key.tertiary.push_back(w.tertiary[cp]);
        } else {
            key.primary.push_back(1000u + cp);
            key.tertiary.push_back(0);
        }
    }
    return key;
}

template <class T>
int compare_sequence(const std::vector<T>& a, const std::vector<T>& b) {
    const auto [ia, ib] = std::mismatch(a.begin(), a.end(), b.begin(), b.end());
    if (ia != a.end() && ib != b.end()) return *ia < *ib ? -1 : 1;
    if (a.size() == b.size()) return 0;
    return a.size() < b.size() ? -1 : 1;
}

unsigned long long array_index_value(std::string_view key) {
    unsigned long long value = 0;
    for (char c : key) value = value * 10 + static_cast<unsigned>(c - '0');
    return value;
}

} // namespace

bool is_array_index(std::string_view key) noexcept {
    if (key.empty() || key.size() > 10) return false;
    if (key.size() > 1 && key[0] == '0') return false;
    for (char c : key) {
        if (c < '0' || c > '9') return false;
    }
    return array_index_value(key) < 4294967295ull;
}

void order_keys(Json& value) {
    if (value.is_array()) {
        for (auto& item : value) order_keys(item);
        return;
    }
    if (!value.is_object()) return;
    bool has_index = false;
    for (auto& [key, item] : value.items()) {
        order_keys(item);
        has_index = has_index || is_array_index(key);
    }
    if (!has_index) return;
    std::vector<std::pair<std::string, Json>> indices;
    std::vector<std::pair<std::string, Json>> names;
    for (auto& [key, member] : value.items()) {
        (is_array_index(key) ? indices : names).emplace_back(key, std::move(member));
    }
    // Sort (index value, position) pairs instead of the members: equal values keep their order, and
    // each member moves once, into its final place.
    std::vector<std::pair<unsigned long long, std::size_t>> order;
    order.reserve(indices.size());
    for (std::size_t position = 0; position < indices.size(); ++position) {
        order.emplace_back(array_index_value(indices[position].first), position);
    }
    std::sort(order.begin(), order.end());
    Json rebuilt = Json::object();
    for (const auto& [index_value, position] : order) {
        rebuilt[indices[position].first] = std::move(indices[position].second);
    }
    for (auto& [name_key, named] : names) rebuilt[name_key] = std::move(named);
    value = std::move(rebuilt);
}

int locale_compare(std::string_view a, std::string_view b) {
    const Key ka = collation_key(a);
    const Key kb = collation_key(b);
    if (int primary = compare_sequence(ka.primary, kb.primary); primary != 0) return primary;
    return compare_sequence(ka.tertiary, kb.tertiary);
}

} // namespace excubitor::js
