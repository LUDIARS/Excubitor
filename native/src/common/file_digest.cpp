// Domain: shared-primitives
#include "common/file_digest.hpp"

#include <lapilli/fs.hpp>

#include <openssl/evp.h>

#include <array>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <vector>

namespace excubitor {

std::string file_sha256(const std::string& path) {
    constexpr std::size_t kPiece = 1 << 16;
    std::ifstream file(lapilli::fs::from_utf8(path), std::ios::binary);
    if (!file) throw std::runtime_error("cannot open the file to take its digest");
    const std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> digest(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    bool good = digest && EVP_DigestInit_ex(digest.get(), EVP_sha256(), nullptr) == 1;
    std::vector<char> piece(kPiece);
    while (good && file) {
        file.read(piece.data(), static_cast<std::streamsize>(piece.size()));
        good = EVP_DigestUpdate(digest.get(), piece.data(), static_cast<std::size_t>(file.gcount())) == 1;
    }
    std::array<unsigned char, EVP_MAX_MD_SIZE> raw{};
    unsigned int length = 0;
    good = good && file.eof() && EVP_DigestFinal_ex(digest.get(), raw.data(), &length) == 1;
    if (!good) throw std::runtime_error("cannot take the file's digest");
    constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    for (unsigned int i = 0; i < length; ++i) {
        out += kHex[raw[i] >> 4];
        out += kHex[raw[i] & 15];
    }
    return out;
}

} // namespace excubitor
