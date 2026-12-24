// Domain: secrets
#include "secrets/encrypted_blob.hpp"

#include "common/js_object.hpp"
#include "common/node_base64.hpp"
#include "secrets/cipher.hpp"

#include <lapilli/crypto.hpp>
#include <lapilli/text.hpp>

namespace excubitor::secrets {

namespace {

const Json* string_field(const Json& object, const char* name) {
    const auto found = object.find(name);
    return found != object.end() && found->is_string() ? &*found : nullptr;
}

} // namespace

bool is_encrypted_blob(const Json& value) {
    if (!value.is_object()) return false;
    const auto version = value.find("v");
    if (version == value.end() || !version->is_number() || lapilli::json::js_number_value(*version) != 1.0) {
        return false;
    }
    return string_field(value, "salt") != nullptr && string_field(value, "data") != nullptr;
}

std::optional<Json> open_encrypted_blob(const Json& blob, const std::string& master_secret) {
    const Json* salt = string_field(blob, "salt");
    const Json* iv = string_field(blob, "iv");
    const Json* tag = string_field(blob, "tag");
    const Json* data = string_field(blob, "data");
    if (salt == nullptr || iv == nullptr || tag == nullptr || data == nullptr) return std::nullopt;
    std::string key = scrypt_key(master_secret, node_base64::decode(salt->get<std::string>()));
    std::optional<std::string> plain;
    try {
        plain = aes_256_gcm_open(key, node_base64::decode(iv->get<std::string>()), {},
                                 node_base64::decode(data->get<std::string>()),
                                 node_base64::decode(tag->get<std::string>()));
    } catch (const std::exception&) {
        plain.reset();  // a bad IV length is a failed open, as in Node
    }
    lapilli::crypto::cleanse(key);
    if (!plain) return std::nullopt;
    auto parsed = lapilli::json::try_parse(lapilli::text::sanitize_utf8(*plain));
    lapilli::crypto::cleanse(*plain);
    if (!parsed) return std::nullopt;
    js::order_keys(*parsed);
    return parsed;
}

Json seal_encrypted_blob(const Json& value, const std::string& master_secret) {
    return seal_encrypted_blob(value, master_secret, lapilli::crypto::random_bytes(16), lapilli::crypto::random_bytes(12));
}

Json seal_encrypted_blob(const Json& value, const std::string& master_secret, const std::string& salt,
                         const std::string& iv) {
    std::string key = scrypt_key(master_secret, salt);
    std::string tag;
    const std::string sealed = aes_256_gcm_seal(key, iv, {}, lapilli::json::stringify(value), tag);
    lapilli::crypto::cleanse(key);
    Json blob = Json::object();
    blob["v"] = 1;
    blob["salt"] = lapilli::crypto::base64_encode(salt);
    blob["iv"] = lapilli::crypto::base64_encode(iv);
    blob["tag"] = lapilli::crypto::base64_encode(tag);
    blob["data"] = lapilli::crypto::base64_encode(sealed);
    return blob;
}

} // namespace excubitor::secrets
