// Domain: secrets
#include "secrets/key_store.hpp"

#include "common/narrow.hpp"
#include "common/node_base64.hpp"
#include "common/node_path.hpp"
#include "common/private_file.hpp"

#include <lapilli/crypto.hpp>
#include <lapilli/fs.hpp>
#include <lapilli/text.hpp>

#include <chrono>
#include <thread>

#ifdef _WIN32
#include <windows.h>
#include <dpapi.h>
#endif

namespace excubitor::secrets {

namespace {

constexpr std::size_t kMaxKeyFileBytes = 64u << 10;

} // namespace

KeyLocation key_location(const std::string& dir, const std::string& base) {
#ifdef _WIN32
    return {KeyStoreKind::dpapi, node_path::join(dir, base + ".dpapi")};
#else
    return {KeyStoreKind::file, node_path::join(dir, base)};
#endif
}

std::optional<std::string> load_stored_key(const KeyLocation& location) {
    const auto read = lapilli::fs::read_file(lapilli::fs::from_utf8(location.path), kMaxKeyFileBytes);
    if (read.status == lapilli::fs::ReadStatus::missing) return std::nullopt;
    if (read.status != lapilli::fs::ReadStatus::ok) throw KeyStoreError("key file unreadable: " + location.path);
    const std::string stored = lapilli::text::js_trim(read.bytes);
    if (location.kind == KeyStoreKind::file) return node_base64::decode(stored);
    // PowerShell's ProtectedData received the raw key bytes (FromBase64String of the input).
    return dpapi_unprotect(node_base64::decode(stored));
}

bool create_stored_key(const KeyLocation& location, const std::string& key) {
    const std::string stored = location.kind == KeyStoreKind::file ? key : dpapi_protect(key);
    try {
        return create_private_file(location.path, lapilli::crypto::base64_encode(stored));
    } catch (const std::exception& error) {
        throw KeyStoreError(std::string("key file not writable: ") + error.what());
    }
}

std::string load_or_create_key(const KeyLocation& location) {
    constexpr std::size_t kKeyBytes = 32;
    constexpr int kAttempts = 20;
    for (int attempt = 1;; ++attempt) {
        try {
            const auto key = load_stored_key(location);
            if (key && key->size() == kKeyBytes) return *key;
            if (key) throw KeyStoreError("key has an unexpected length: " + location.path);
            (void)create_stored_key(location, lapilli::crypto::random_bytes(kKeyBytes));
        } catch (const KeyStoreError&) {
            // Another process may be writing the file at this moment.
            if (attempt >= kAttempts) throw;
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
    }
}

std::string dpapi_unprotect(const std::string& blob) {
#ifdef _WIN32
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): DPAPI takes and returns BYTE* (§C2.5)
    DATA_BLOB in{narrow<DWORD>(blob.size()), reinterpret_cast<BYTE*>(const_cast<char*>(blob.data()))};
    DATA_BLOB out{};
    if (!CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) {
        throw KeyStoreError("DPAPI Unprotect failed");
    }
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): DPAPI takes and returns BYTE* (§C2.5)
    std::string plain(reinterpret_cast<const char*>(out.pbData), out.cbData);
    SecureZeroMemory(out.pbData, out.cbData);
    LocalFree(out.pbData);
    return plain;
#else
    (void)blob;
    throw KeyStoreError("DPAPI Unprotect failed");
#endif
}

std::string dpapi_protect(const std::string& plain) {
#ifdef _WIN32
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): DPAPI takes and returns BYTE* (§C2.5)
    DATA_BLOB in{narrow<DWORD>(plain.size()), reinterpret_cast<BYTE*>(const_cast<char*>(plain.data()))};
    DATA_BLOB out{};
    if (!CryptProtectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) {
        throw KeyStoreError("DPAPI Protect failed");
    }
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): DPAPI takes and returns BYTE* (§C2.5)
    std::string blob(reinterpret_cast<const char*>(out.pbData), out.cbData);
    LocalFree(out.pbData);
    return blob;
#else
    (void)plain;
    throw KeyStoreError("DPAPI Protect failed");
#endif
}

} // namespace excubitor::secrets
