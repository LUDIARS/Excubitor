// Domain: local-postgres
// @spec 管制の PC の Postgres
#include "local_postgres/credentials.hpp"
#include "common/narrow.hpp"
#include "common/number_text.hpp"

#include <lapilli/crypto.hpp>
#include <lapilli/url.hpp>

#include <openssl/evp.h>

#include <algorithm>
#include <regex>
#include <stdexcept>

namespace excubitor::local_postgres {
namespace {

std::string address(int port) {
    if (port < 1 || port > 65535) throw std::runtime_error("the port must come from the catalog");
    return "127.0.0.1:" + std::to_string(port);
}

} // namespace

std::string generate_password() { return lapilli::crypto::base64url_encode(lapilli::crypto::random_bytes(32)); }

std::string database_url(const std::string& role, const std::string& password, int port, const std::string& database) {
    using lapilli::url::encode_uri_component;
    return "postgres://" + encode_uri_component(role) + ":" + encode_uri_component(password) + "@" + address(port) + "/" + encode_uri_component(database);
}

std::string kvs_url(const std::string& user, const std::string& password, int port) {
    using lapilli::url::encode_uri_component;
    return "redis://" + encode_uri_component(user) + ":" + encode_uri_component(password) + "@" + address(port);
}

std::string pgpass_line(const std::string& role, const std::string& password, int port) {
    const auto escaped = [](const std::string& text) {
        std::string out;
        for (const char c : text) {
            if (c == '\\' || c == ':') out += '\\';
            out += c;
        }
        return out;
    };
    return address(port) + ":*:" + escaped(role) + ":" + escaped(password) + "\n";
}

std::string scram_verifier(const std::string& password, const ScramOptions& options) {
    const bool printable = std::all_of(password.begin(), password.end(), [](unsigned char c) { return c >= 0x21 && c <= 0x7e; });
    if (password.size() < 16 || !printable) throw std::runtime_error("password must be at least 16 printable ASCII characters without spaces");
    const std::string salt = options.salt.value_or(lapilli::crypto::random_bytes(options.salt ? 0 : 16));
    std::string salted(32, '\0');
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): OpenSSL takes bytes as unsigned char* (§C2.5)
    if (PKCS5_PBKDF2_HMAC(password.data(), narrow<int>(password.size()), reinterpret_cast<const unsigned char*>(salt.data()), narrow<int>(salt.size()),
                          // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): OpenSSL takes bytes as unsigned char* (§C2.5)
                          options.iterations, EVP_sha256(), narrow<int>(salted.size()), reinterpret_cast<unsigned char*>(salted.data())) != 1) {
        throw std::runtime_error("the SCRAM verifier could not be made");
    }
    using namespace lapilli::crypto;
    const std::string stored_key = sha256_raw(hmac_sha256(salted, "Client Key"));
    const std::string server_key = hmac_sha256(salted, "Server Key");
    return "SCRAM-SHA-256$" + std::to_string(options.iterations) + ":" + base64_encode(salt) + "$" + base64_encode(stored_key) + ":" + base64_encode(server_key);
}

bool verifier_matches(const std::string& verifier, const std::string& password) {
    static const std::regex kShape(R"(SCRAM-SHA-256\$([0-9]{1,9}):([A-Za-z0-9+/=]+)\$.*)");
    std::smatch parts;
    if (!std::regex_match(verifier, parts, kShape)) return false;
    try {
        ScramOptions options;
        options.iterations = require_integer<int>(parts[1].str());
        options.salt = lapilli::crypto::base64_decode(parts[2].str());
        return options.salt && scram_verifier(password, options) == verifier;
    } catch (const std::exception&) {
        return false;
    }
}

} // namespace excubitor::local_postgres
