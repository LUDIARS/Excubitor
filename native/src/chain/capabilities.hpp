// Domain: service-chain
// @spec サービスの作業チェーン / Concordia からの実行
// What this service declares to Concordia (spec/interface/capabilities.json, which is built in), and whether a request keeps
// to it.
#pragma once

#include <portus/json.hpp>

#include <cstdint>
#include <string>

namespace excubitor::chain {

/** The declaration, parsed once. */
const portus::Json& capabilities();
/** The SHA-256 of its deterministic CBOR (`declRev`), in lower-case hex. */
const std::string& capabilities_revision();

/** One entry of `answers`, null for a subject this service does not have. */
const portus::Json* capability(const std::string& subject);
/** `args` has the keys and values the entry's `needs` allows. */
bool args_allowed(const portus::Json& answer, const portus::Json& args);

/** The SHA-256 of a value's deterministic CBOR in lower-case hex, empty when CBOR cannot carry it. */
std::string cbor_sha256(const portus::Json& value);

} // namespace excubitor::chain
