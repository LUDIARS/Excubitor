// Domain: pg-backup
// The encrypted backup file (src/pg-backup/crypto.ts): AES-256-GCM in chunks that are checked one by one, so that a restore can
// feed pg_restore as it reads and still never passes on a byte that was not checked.
//
//   header (32 bytes) = "LDPGBK01" | key id (8) | nonce prefix (7) | 0 | chunk size (u32 BE) | 0 0 0 0
//   chunk             = length (u32 BE) | ciphertext | GCM tag (16)
//   nonce             = nonce prefix (7) | chunk counter (u32 BE) | 1 on the last chunk else 0
//
// The header is part of what each chunk's tag covers. The counter refuses chunks that were moved or left out, the last chunk's
// mark refuses a file that was cut off, and nothing may follow the last chunk.
#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace excubitor::pg_backup {

/** 32 random bytes, base64url: what the Vault keeps. */
std::string generate_key();
/** Its 32 bytes. Throws for anything else, without quoting it. */
std::string parse_key(const std::string& text);
/** 8 bytes as hex, made from the key and no secret: a file's header holds it. */
std::string key_id(const std::string& key);

inline constexpr std::size_t kChunkBytes = 1024 * 1024;

class Sealer {
public:
    explicit Sealer(std::string key, std::size_t chunk_bytes = kChunkBytes);
    /** What can be written of the file now. */
    std::string add(std::string_view plain);
    /** The rest of the file. */
    std::string finish();

private:
    std::string seal(std::string_view plain, bool last);

    std::string key_;
    std::size_t chunk_bytes_;
    std::string header_;
    std::string pending_;
    std::uint64_t counter_ = 0;
    bool header_sent_ = false;
};

/** Reads such a file in pieces of any size. Both throw std::runtime_error for one that is damaged, cut off or of another key. */
class Opener {
public:
    /** Every key that may have written it: the header names the one. */
    explicit Opener(const std::vector<std::string>& keys);
    std::string add(std::string_view sealed);
    void finish() const;

private:
    void read_header();

    std::map<std::string, std::string> keys_;
    std::string buffer_;
    std::string header_;
    std::string key_;
    std::size_t chunk_bytes_ = 0;
    std::uint64_t counter_ = 0;
    bool finished_ = false;
};

} // namespace excubitor::pg_backup
