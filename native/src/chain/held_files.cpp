// Domain: service-chain
#include "chain/held_files.hpp"

#include "common/file_digest.hpp"

#include <lapilli/crypto.hpp>
#include <lapilli/fs.hpp>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <stdexcept>

namespace excubitor::chain {
namespace {

constexpr std::int64_t kUnreadMs = 900'000;
constexpr std::size_t kMostHeld = 8;
constexpr std::size_t kRefBytes = 32;

} // namespace

portus::Json FileNote::json() const { return portus::Json::object({{"ref", ref}, {"bytes", static_cast<double>(bytes)}, {"sha256", sha256}}); }

std::optional<FileNote> FileNote::read(const portus::Json& value) {
    if (!value.is_object()) return std::nullopt;
    const auto* ref = value.find("ref");
    const auto* bytes = value.find("bytes");
    const auto* sha256 = value.find("sha256");
    // The CBOR of a frame has whole numbers only.
    if (ref == nullptr || !ref->is_string() || bytes == nullptr || !bytes->is_number() || bytes->as_number() < 0 || sha256 == nullptr || !sha256->is_string()) return std::nullopt;
    return FileNote{ref->as_string(), static_cast<std::uint64_t>(bytes->as_number()), sha256->as_string()};
}

std::vector<HeldFiles::Held> HeldFiles::forget(const std::string& service, std::int64_t now) {
    std::vector<Held> out;
    std::vector<std::pair<std::int64_t, std::string>> own;
    for (auto at = files_.begin(); at != files_.end();) {
        if (now - at->second.used_ms > kUnreadMs) {
            out.push_back(std::move(at->second));
            at = files_.erase(at);
            continue;
        }
        if (at->second.service == service) own.emplace_back(at->second.used_ms, at->first);
        ++at;
    }
    std::ranges::sort(own);
    for (std::size_t over = 0; over + kMostHeld <= own.size(); ++over) out.push_back(std::move(files_.extract(own[over].second).mapped()));
    return out;
}

FileNote HeldFiles::hold(const std::string& service, const std::string& path, std::shared_ptr<const void> keeps, Permit permit) {
    FileNote note{lapilli::crypto::random_hex(kRefBytes), std::filesystem::file_size(lapilli::fs::from_utf8(path)), file_sha256(path)};
    const auto now = now_ms_();
    // What goes away takes its folder with it: not under the lock.
    std::vector<Held> gone;
    std::lock_guard lock(mutex_);
    gone = forget(service, now);
    files_[note.ref] = Held{service, path, note.bytes, std::move(keeps), std::move(permit), now};
    return note;
}

void HeldFiles::drop(const std::string& ref) {
    std::optional<Held> gone;
    std::lock_guard lock(mutex_);
    if (auto node = files_.extract(ref)) gone = std::move(node.mapped());
}

HeldFiles::Piece HeldFiles::read(const std::string& service, const std::string& ref, std::uint64_t offset, const std::string& grant) {
    const auto refused = [](const char* reason) { return Piece{{}, false, std::string(reason)}; };
    Permit permit;
    {
        std::lock_guard lock(mutex_);
        const auto found = files_.find(ref);
        if (found == files_.end() || found->second.service != service) return refused("file_not_held");
        if (offset > 0 && !found->second.opened) return refused("file_not_opened");
        if (offset > found->second.bytes) return refused("invalid_offset");
        if (offset == 0) permit = found->second.permit;
    }
    if (permit) {
        if (auto reason = permit(grant)) return Piece{{}, false, std::move(reason)};
    }
    std::shared_ptr<const void> keeps;
    std::string path;
    std::uint64_t bytes = 0;
    {
        std::lock_guard lock(mutex_);
        const auto found = files_.find(ref);
        if (found == files_.end()) return refused("file_not_held");
        found->second.opened = true;
        found->second.used_ms = now_ms_();
        keeps = found->second.keeps;
        path = found->second.path;
        bytes = found->second.bytes;
    }
    Piece out;
    out.bytes.resize(static_cast<std::size_t>(std::min<std::uint64_t>(kPiece, bytes - offset)));
    std::ifstream file(lapilli::fs::from_utf8(path), std::ios::binary);
    file.seekg(static_cast<std::streamoff>(offset));
    file.read(out.bytes.data(), static_cast<std::streamsize>(out.bytes.size()));
    if (!file || static_cast<std::size_t>(file.gcount()) != out.bytes.size()) return refused("file_unreadable");
    out.last = offset + out.bytes.size() == bytes;
    return out;
}

} // namespace excubitor::chain
