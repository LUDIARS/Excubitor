// Domain: test-environment
// A key made for one run of a test, and the certificate a service makes of its key at each start.
#pragma once

#include <celeritas/identity.hpp>
#include <portus/tls_mutual.hpp>

#include <openssl/bio.h>
#include <openssl/evp.h>
#include <openssl/pem.h>

#include <memory>
#include <stdexcept>
#include <string>

namespace excubitor::test {

using KeyHandle = std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)>;

inline KeyHandle throwaway_key() {
    KeyHandle key(EVP_PKEY_Q_keygen(nullptr, nullptr, "ED25519"), EVP_PKEY_free);
    if (!key) throw std::runtime_error("no key for the test");
    return key;
}

inline celeritas::Identity identity_of_key(const std::string& private_key_pem) { return {.certificate_pem = portus::tls_self_signed(private_key_pem), .private_key_pem = private_key_pem}; }

inline celeritas::Identity throwaway_identity() {
    const auto key = throwaway_key();
    const std::unique_ptr<BIO, decltype(&BIO_free)> bio(BIO_new(BIO_s_mem()), BIO_free);
    PEM_write_bio_PrivateKey(bio.get(), key.get(), nullptr, nullptr, 0, nullptr, nullptr);
    std::string pem(static_cast<std::size_t>(BIO_pending(bio.get())), '\0');
    (void)BIO_read(bio.get(), pem.data(), static_cast<int>(pem.size()));
    return identity_of_key(pem);
}

} // namespace excubitor::test
