// Domain: catalog
// js-yaml 4 `load()` (DEFAULT_SCHEMA) on top of yaml-cpp's parser: the catalog and the runtime
// config must turn into the same JavaScript values the Node version validates.
//   - plain scalars resolve as js-yaml does: null, bool (true/True/TRUE...), int (0b/0o/0x, '_'),
//     float (.inf/.nan, '_'), timestamp, else string; quoted and block scalars are strings
//   - mapping keys become strings (String(key)); a duplicated key is an error; `<<` merges
//   - objects come out in JavaScript property order
// A timestamp becomes a JSON binary value: no schema accepts a Date, and nothing prints one.
#pragma once

#include <lapilli/json.hpp>

#include <optional>
#include <stdexcept>
#include <string_view>

namespace excubitor::catalog {

using Json = lapilli::Json;

class YamlError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

/** load(text): nullopt for an empty stream (undefined). Throws YamlError. */
std::optional<Json> load_yaml(std::string_view text);

/** The value one plain scalar resolves to (exposed for tests). */
Json resolve_plain_scalar(const std::string& text);

} // namespace excubitor::catalog
