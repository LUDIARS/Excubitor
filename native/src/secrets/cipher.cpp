// Domain: secrets
// @spec 13. v0.4 — 設定ファイル
#include "secrets/cipher.hpp"

#include <openssl/evp.h>

#include <cstdint>
#include <memory>
#include <stdexcept>

namespace excubitor::secrets {

namespace {

struct CipherCtxDeleter {
    void operator()(EVP_CIPHER_CTX* ctx) const noexcept { EVP_CIPHER_CTX_free(ctx); }
};
using CipherCtx = std::unique_ptr<EVP_CIPHER_CTX, CipherCtxDeleter>;

// NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): OpenSSL takes bytes as unsigned char* (§C2.5)
const unsigned char* bytes(std::string_view text) { return reinterpret_cast<const unsigned char*>(text.data()); }
// NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): OpenSSL takes bytes as unsigned char* (§C2.5)
unsigned char* bytes(std::string& text) { return reinterpret_cast<unsigned char*>(text.data()); }

bool fits_int(std::size_t size) { return size <= static_cast<std::size_t>(INT32_MAX); }

CipherCtx start(std::string_view key, std::string_view iv, bool encrypt) {
    if (key.size() != 32) throw std::invalid_argument("AES-256-GCM needs a 32-byte key");
    if (iv.empty() || !fits_int(iv.size())) throw std::invalid_argument("AES-256-GCM needs an IV");
    CipherCtx ctx(EVP_CIPHER_CTX_new());
    if (!ctx) throw std::runtime_error("EVP_CIPHER_CTX_new failed");
    const auto init = encrypt ? EVP_EncryptInit_ex : EVP_DecryptInit_ex;
    if (init(ctx.get(), EVP_aes_256_gcm(), nullptr, nullptr, nullptr) != 1
        || EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_SET_IVLEN, static_cast<int>(iv.size()), nullptr) != 1
        || init(ctx.get(), nullptr, nullptr, bytes(key), bytes(iv)) != 1) {
        throw std::runtime_error("AES-256-GCM initialisation failed");
    }
    return ctx;
}

bool add_aad(EVP_CIPHER_CTX* ctx, std::string_view aad, bool encrypt) {
    if (aad.empty()) return true;
    if (!fits_int(aad.size())) return false;
    int unused = 0;
    const auto update = encrypt ? EVP_EncryptUpdate : EVP_DecryptUpdate;
    return update(ctx, nullptr, &unused, bytes(aad), static_cast<int>(aad.size())) == 1;
}

} // namespace

std::string scrypt_key(std::string_view password, std::string_view salt) {
    std::string key(32, '\0');
    // Node's defaults: N=16384, r=8, p=1, maxmem=32 MiB.
    if (EVP_PBE_scrypt(password.data(), password.size(), bytes(salt), salt.size(), 16384, 8, 1, 32u << 20,
                       bytes(key), key.size()) != 1) {
        throw std::runtime_error("scrypt failed");
    }
    return key;
}

std::optional<std::string> aes_256_gcm_open(std::string_view key, std::string_view iv, std::string_view aad,
                                            std::string_view ciphertext, std::string_view tag) {
    if (tag.empty() || tag.size() > 16 || !fits_int(ciphertext.size())) return std::nullopt;
    CipherCtx ctx = start(key, iv, false);
    if (!add_aad(ctx.get(), aad, false)) return std::nullopt;
    std::string plain(ciphertext.size(), '\0');
    int written = 0;
    if (!ciphertext.empty()
        && EVP_DecryptUpdate(ctx.get(), bytes(plain), &written, bytes(ciphertext), static_cast<int>(ciphertext.size()))
               != 1) {
        return std::nullopt;
    }
    std::string tag_copy(tag);
    if (EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_SET_TAG, static_cast<int>(tag_copy.size()), tag_copy.data()) != 1) {
        return std::nullopt;
    }
    int final_written = 0;
    if (EVP_DecryptFinal_ex(ctx.get(), bytes(plain) + written, &final_written) != 1) return std::nullopt;
    plain.resize(static_cast<std::size_t>(written + final_written));
    return plain;
}

std::string aes_256_gcm_seal(std::string_view key, std::string_view iv, std::string_view aad,
                             std::string_view plaintext, std::string& tag_out) {
    if (!fits_int(plaintext.size())) throw std::invalid_argument("plaintext too large");
    CipherCtx ctx = start(key, iv, true);
    if (!add_aad(ctx.get(), aad, true)) throw std::runtime_error("AES-256-GCM AAD failed");
    std::string sealed(plaintext.size(), '\0');
    int written = 0;
    if (!plaintext.empty()
        && EVP_EncryptUpdate(ctx.get(), bytes(sealed), &written, bytes(plaintext), static_cast<int>(plaintext.size()))
               != 1) {
        throw std::runtime_error("AES-256-GCM encryption failed");
    }
    int final_written = 0;
    if (EVP_EncryptFinal_ex(ctx.get(), bytes(sealed) + written, &final_written) != 1) {
        throw std::runtime_error("AES-256-GCM encryption failed");
    }
    sealed.resize(static_cast<std::size_t>(written + final_written));
    tag_out.assign(16, '\0');
    if (EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_GET_TAG, 16, tag_out.data()) != 1) {
        throw std::runtime_error("AES-256-GCM tag failed");
    }
    return sealed;
}

} // namespace excubitor::secrets
