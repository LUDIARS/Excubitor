// Domain: shared-primitives
// JavaScript object semantics the Node version relies on without saying so.
//   - Property order: array-index keys ("0", "1", ... below 2^32 - 1) come first in ascending
//     numeric order, then the other string keys in insertion order. JSON.parse, js-yaml and object
//     spreads all produce that order, and Object.keys / JSON.stringify report it.
//   - String#localeCompare with the default collator (ICU, the user's locale), used to sort paths
//     and names. Only the ASCII part of the order is reproduced exactly (see collate()).
#pragma once

#include <lapilli/json.hpp>

#include <string_view>

namespace excubitor::js {

using Json = lapilli::Json;

/** True when `key` is a canonical array index ("0", "17"; not "017", "-1" or >= 4294967295). */
bool is_array_index(std::string_view key) noexcept;

/** Reorders every object in `value` (recursively) into JavaScript property order. */
void order_keys(Json& value);

/**
 * a.localeCompare(b) for the default collator: -1 / 0 / 1. ASCII follows ICU's root order
 * (whitespace, punctuation, symbols, digits, letters; case only breaks ties, lower case first).
 * Other characters sort after ASCII by code point.
 */
int locale_compare(std::string_view a, std::string_view b);

struct LocaleLess {
    bool operator()(std::string_view a, std::string_view b) const { return locale_compare(a, b) < 0; }
};

} // namespace excubitor::js
