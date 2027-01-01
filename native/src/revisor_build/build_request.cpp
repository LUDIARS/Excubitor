// Domain: federation
#include "revisor_build/build_request.hpp"

#include "catalog/zod.hpp"
#include "common/iso_datetime.hpp"
#include "common/json_fields.hpp"

#include <lapilli/crypto.hpp>
#include <lapilli/text.hpp>

#include <algorithm>
#include <regex>
#include <set>

namespace excubitor::revisor_build {
namespace {

constexpr std::size_t kMostTests = 100;
constexpr std::size_t kMostInputs = 4096;

zod::SchemaPtr pattern(const std::string& text) { return zod::string({.pattern = text}); }

const zod::SchemaPtr& environment_schema() {
    static const zod::SchemaPtr kSchema = [] {
        const auto name = zod::string({.min = 1, .max = 200});
        return zod::object({{"os", zod::enumeration({"windows", "linux", "macos"})},
                            {"arch", pattern("^[a-z0-9_]{2,16}$")},
                            {"toolchain", zod::object({{"name", name}, {"version", name}}, true)},
                            {"cmake", zod::optional(name)}},
                           true);
    }();
    return kSchema;
}

const zod::SchemaPtr& request_schema() {
    static const zod::SchemaPtr kSchema = [] {
        const auto name = zod::string({.min = 1, .max = 200});
        const auto exchange_id = pattern("^[A-Za-z0-9._-]{1,80}$");
        const auto whole = [](double min, double max) { return zod::number({.integer = true, .min = min, .max = max}); };
        const auto input = zod::object({{"path", zod::string({.min = 1, .max = 1024})},
                                        {"size", whole(0, static_cast<double>(kMaxInputBytes))},
                                        {"sha256", pattern("^[a-f0-9]{64}$")},
                                        {"gitBlob", pattern("^[a-f0-9]{40}([a-f0-9]{24})?$")}},
                                       true);
        return zod::object({{"schema", zod::enumeration({"revisor.cloud-build.request/1"})},
                            {"requestId", pattern("^[A-Za-z0-9_-][A-Za-z0-9._-]{0,119}$")},
                            {"pullRequest", zod::object({{"id", exchange_id},
                                                         {"number", zod::number({.integer = true, .positive = true})},
                                                         {"repository", pattern("^[\\w.-]+\\/[\\w.-]+$")}},
                                                        true)},
                            {"headSha", pattern("^[a-f0-9]{40}$")},
                            {"runId", exchange_id},
                            {"shardId", name},
                            {"shard", zod::object({{"index", zod::number({.integer = true, .min = 0.0})}, {"count", whole(1, 1000)}}, true)},
                            {"nonce", pattern("^[a-f0-9]{32}$")},
                            {"tests", zod::array(name, 1)},
                            {"environment", environment_schema()},
                            {"inputs", zod::array(input, 1)},
                            {"issuedAt", zod::string()},
                            {"expiresAt", zod::string()}},
                           true);
    }();
    return kSchema;
}

Json parsed(const zod::SchemaPtr& schema, const Json& document) {
    zod::Context context;
    auto value = zod::safe_parse(*schema, document, context);
    if (!value) throw BuildShapeError("invalid_build_request: " + context.first_issue().value_or("invalid"));
    return std::move(*value);
}

long long instant(const Json& document, const char* key) {
    const auto at = parse_iso_datetime(fields::text_or_empty(document, key));
    if (!at) throw BuildShapeError(std::string("invalid_build_request: ") + key + ": Invalid datetime");
    return *at;
}

/** A name Windows keeps for a device, with or without an ending. */
bool is_device_name(const std::string& lower) {
    static const std::regex kDevice("^(con|prn|aux|nul|com[1-9]|lpt[1-9])(\\.|$)");
    return std::regex_search(lower, kDevice);
}

/** A part of a path every system takes. */
bool is_portable_part(const std::string& part) {
    const auto refused = [](char c) { return static_cast<unsigned char>(c) < 0x20 || std::string_view("<>:\"\\|?*").find(c) != std::string_view::npos; };
    if (part.empty() || std::any_of(part.begin(), part.end(), refused) || part.back() == '.' || part.back() == ' ') return false;
    const std::string lower = lapilli::text::ascii_lower(part);
    return lower != ".git" && !is_device_name(lower);
}

std::vector<std::string> parts_of(const std::string& path) {
    std::vector<std::string> parts{""};
    for (const char c : path) {
        if (c == '/') parts.emplace_back();
        else parts.back() += c;
    }
    return parts;
}

} // namespace

bool is_request_id(const std::string& text) {
    const auto allowed = [](char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.'; };
    return !text.empty() && text.size() <= 120 && text.front() != '.' && std::all_of(text.begin(), text.end(), allowed);
}

Json parse_build_environment(const Json& value) { return parsed(environment_schema(), value); }

BuildRequest parse_build_request(const Json& document) {
    const Json value = parsed(request_schema(), document);
    BuildRequest request;
    request.id = value["requestId"].get<std::string>();
    request.repository = value["pullRequest"]["repository"].get<std::string>();
    request.head_sha = value["headSha"].get<std::string>();
    request.shard_id = value["shardId"].get<std::string>();
    request.nonce = value["nonce"].get<std::string>();
    for (const Json& test : value["tests"]) request.tests.push_back(test.get<std::string>());
    request.environment = value["environment"];
    for (const Json& input : value["inputs"]) {
        request.inputs.push_back({input["path"].get<std::string>(), static_cast<std::size_t>(input["size"].get<double>()), input["sha256"].get<std::string>()});
    }
    if (request.tests.size() > kMostTests || request.inputs.size() > kMostInputs) throw BuildShapeError("invalid_build_request: too many entries");
    request.issued_at = instant(value, "issuedAt");
    request.expires_at = instant(value, "expiresAt");
    return request;
}

std::string canonical_json(const Json& value) {
    if (value.is_array()) {
        std::string out = "[";
        for (const Json& item : value) out += (out.size() > 1 ? "," : "") + canonical_json(item);
        return out + "]";
    }
    if (!value.is_object()) return lapilli::json::stringify(value);
    std::vector<std::string> keys;
    for (const auto& item : value.items()) keys.push_back(item.key());
    std::sort(keys.begin(), keys.end(), [](const std::string& a, const std::string& b) { return lapilli::text::js_compare(a, b) < 0; });
    std::string out = "{";
    for (const auto& key : keys) out += (out.size() > 1 ? "," : "") + lapilli::json::stringify(Json(key)) + ":" + canonical_json(value[key]);
    return out + "}";
}

std::string digest_of(const Json& document) { return lapilli::crypto::sha256_hex(canonical_json(document)); }

std::string normalize_input_path(const std::string& given) {
    static const std::regex kSecret("(^|/)\\.env($|\\.)|\\.(pem|key|pfx|p12|db)$|(^|/)credentials[^/]*$|(^|/)id_(rsa|ed25519|ecdsa)[^/]*$|\\.sqlite[^/]*$",
                                    std::regex::ECMAScript | std::regex::icase);
    std::string path = lapilli::text::js_trim(given);
    std::replace(path.begin(), path.end(), '\\', '/');
    const bool drive = path.size() >= 2 && path[1] == ':' && ((path[0] >= 'a' && path[0] <= 'z') || (path[0] >= 'A' && path[0] <= 'Z'));
    const auto parts = parts_of(path);
    const bool stays = std::none_of(parts.begin(), parts.end(), [](const std::string& part) { return part.empty() || part == "." || part == ".."; });
    if (path.empty() || path.front() == '/' || drive || !stays || parts.front() == ".git" || std::regex_search(path, kSecret)) {
        throw BuildError("invalid_build_input_path");
    }
    return path;
}

void check_manifest(const BuildRequest& request) {
    std::set<std::string> seen;
    std::size_t total = 0;
    for (const auto& input : request.inputs) {
        const auto parts = parts_of(input.path);
        const bool good = std::all_of(parts.begin(), parts.end(), is_portable_part) && normalize_input_path(input.path) == input.path;
        // Two spellings of one name would be one file where names ignore case.
        if (!good || !seen.insert(lapilli::text::ascii_lower(input.path)).second) throw BuildError("invalid_build_input_path");
        total += input.size;
        if (total > kMaxInputBytes) throw BuildError("build_inputs_too_large");
    }
}

bool environment_fits(const Json& required, const Json& actual) {
    const auto name = [](const Json& environment) { return lapilli::text::ascii_lower(environment["toolchain"]["name"].get<std::string>()); };
    return required["os"] == actual["os"] && required["arch"] == actual["arch"] && name(required) == name(actual) &&
           required["toolchain"]["version"] == actual["toolchain"]["version"] &&
           (!required.contains("cmake") || (actual.contains("cmake") && required["cmake"] == actual["cmake"]));
}

std::string operation_id_of(const std::string& request_id) { return "revisor-build-" + lapilli::crypto::sha256_hex(request_id); }

bool belongs_to(const Json& result, const BuildRequest& request, const std::string& digest) {
    const auto is = [&result](const char* key, const std::string& value) { return fields::text(result, key) == value; };
    return is("requestId", request.id) && is("headSha", request.head_sha) && is("shardId", request.shard_id) && is("nonce", request.nonce) &&
           is("requestDigest", digest);
}

std::optional<std::string> refusal_to_send(const BuildRequest& request, long long now_ms, bool has_peer) {
    const std::string os = request.environment["os"].get<std::string>();
    if (request.expires_at <= now_ms) return "request_expired";
    if (os == "linux") return "codex_cloud_transport_unavailable";
    if (os != "macos") return "unsupported_os";
    return has_peer ? std::nullopt : std::optional<std::string>("macos_peer_not_configured");
}

} // namespace excubitor::revisor_build
