// Domain: pg-backup
#include "pg_backup/format.hpp"

#include "secrets/cipher.hpp"

#include <lapilli/crypto.hpp>

#include <stdexcept>

namespace excubitor::pg_backup {
namespace {

constexpr std::string_view kMagic = "LDPGBK01";
constexpr std::size_t kHeaderBytes = 32;
constexpr std::size_t kTagBytes = 16;
constexpr std::size_t kKeyBytes = 32;
constexpr std::size_t kMaxChunkBytes = 16 * 1024 * 1024;

std::string u32(std::uint64_t value) {
    std::string bytes(4, '\0');
    for (int i = 3; i >= 0; --i, value >>= 8) bytes[static_cast<std::size_t>(i)] = static_cast<char>(value & 0xff);
    return bytes;
}

std::size_t read_u32(std::string_view bytes) {
    std::size_t value = 0;
    for (std::size_t i = 0; i < 4; ++i) value = (value << 8) | static_cast<unsigned char>(bytes[i]);
    return value;
}

std::string nonce(const std::string& header, std::uint64_t counter, bool last) { return header.substr(16, 7) + u32(counter) + std::string(1, last ? '\1' : '\0'); }

} // namespace

std::string generate_key() { return lapilli::crypto::base64url_encode(lapilli::crypto::random_bytes(kKeyBytes)); }

std::string parse_key(const std::string& text) {
    const auto key = lapilli::crypto::base64url_decode(text);
    if (!key || key->size() != kKeyBytes) throw std::runtime_error("the backup encryption key is missing or malformed");
    return *key;
}

std::string key_id(const std::string& key) {
    return lapilli::crypto::sha256_hex(std::string("ludiars-pg-backup-key-id") + '\0' + key).substr(0, 16);
}

Sealer::Sealer(std::string key, std::size_t chunk_bytes) : key_(std::move(key)), chunk_bytes_(chunk_bytes) {
    if (key_.size() != kKeyBytes) throw std::runtime_error("the backup encryption key must be 32 bytes");
    if (chunk_bytes < 1 || chunk_bytes > kMaxChunkBytes) throw std::runtime_error("bad chunk size");
    header_ = std::string(kMagic) + lapilli::crypto::from_hex(key_id(key_)).value() + lapilli::crypto::random_bytes(7) + '\0' + u32(chunk_bytes) + std::string(4, '\0');
}

std::string Sealer::seal(std::string_view plain, bool last) {
    if (counter_ > 0xffffffff) throw std::runtime_error("backup too large for one file");
    std::string tag;
    const std::string body = secrets::aes_256_gcm_seal(key_, nonce(header_, counter_, last), header_, plain, tag);
    ++counter_;
    return u32(body.size()) + body + tag;
}

std::string Sealer::add(std::string_view plain) {
    std::string out = header_sent_ ? std::string() : header_;
    header_sent_ = true;
    pending_ += plain;
    // At least one byte stays: which chunk is the last is known only at the end.
    std::size_t used = 0;
    for (; pending_.size() - used > chunk_bytes_; used += chunk_bytes_) out += seal(std::string_view(pending_).substr(used, chunk_bytes_), false);
    pending_.erase(0, used);
    return out;
}

std::string Sealer::finish() {
    std::string out = add({});
    out += seal(pending_, true);
    return out;
}

Opener::Opener(const std::vector<std::string>& keys) {
    for (const auto& key : keys) keys_[key_id(key)] = key;
}

void Opener::read_header() {
    if (!buffer_.starts_with(kMagic)) throw std::runtime_error("not a pg-backup file");
    header_ = buffer_.substr(0, kHeaderBytes);
    buffer_.erase(0, kHeaderBytes);
    const auto key = keys_.find(lapilli::crypto::to_hex(std::string_view(header_).substr(8, 8)));
    if (key == keys_.end()) throw std::runtime_error("no key in Vault matches this backup (it was written with a key that has been removed)");
    key_ = key->second;
    chunk_bytes_ = read_u32(std::string_view(header_).substr(24, 4));
    if (chunk_bytes_ < 1 || chunk_bytes_ > kMaxChunkBytes) throw std::runtime_error("not a pg-backup file");
}

std::string Opener::add(std::string_view sealed) {
    buffer_ += sealed;
    std::string out;
    if (header_.empty()) {
        if (buffer_.size() < kHeaderBytes) return out;
        read_header();
    }
    std::size_t at = 0;
    const std::string_view bytes = buffer_;
    while (bytes.size() - at >= 4) {
        const std::size_t length = read_u32(bytes.substr(at));
        if (length > chunk_bytes_) throw std::runtime_error("the backup file is damaged");
        if (finished_) throw std::runtime_error("the backup file has data after its last chunk");
        if (bytes.size() - at < 4 + length + kTagBytes) break;
        const auto body = bytes.substr(at + 4, length);
        const auto tag = bytes.substr(at + 4 + length, kTagBytes);
        auto plain = secrets::aes_256_gcm_open(key_, nonce(header_, counter_, false), header_, body, tag);
        if (!plain) {
            plain = secrets::aes_256_gcm_open(key_, nonce(header_, counter_, true), header_, body, tag);
            finished_ = plain.has_value();
        }
        if (!plain) throw std::runtime_error("the backup file failed authentication (damaged, altered or reordered)");
        ++counter_;
        out += *plain;
        at += 4 + length + kTagBytes;
    }
    buffer_.erase(0, at);
    if (finished_ && !buffer_.empty()) throw std::runtime_error("the backup file has data after its last chunk");
    return out;
}

void Opener::finish() const {
    if (header_.empty()) throw std::runtime_error("not a pg-backup file");
    if (!finished_ || !buffer_.empty()) throw std::runtime_error("the backup file is truncated");
}

} // namespace excubitor::pg_backup
