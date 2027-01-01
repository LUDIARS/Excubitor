// Domain: service-chain
// @spec サービスの作業チェーン / 大きい中身
// What is too large for a frame: the holder puts a file here for one service and gives it the name; that service reads it piece
// by piece (site.file.read, spec/interface/service-link.md) and compares the length and the SHA-256 it was told.
#pragma once

#include <portus/json.hpp>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace excubitor::chain {

/** What the other side is told of a file. */
struct FileNote {
    std::string ref;
    std::uint64_t bytes = 0;
    std::string sha256;

    [[nodiscard]] portus::Json json() const;
    /** nullopt: something else. */
    static std::optional<FileNote> read(const portus::Json& value);
};

/** Thread-safety: thread-safe. Reentrancy: `permit` is called without the lock held. */
class HeldFiles {
public:
    /** One piece, before it becomes text for the frame. */
    static constexpr std::size_t kPiece = std::size_t{512} * 1024;
    /** Asked with the credential of the first piece; the reason it may not be read, or nothing. */
    using Permit = std::function<std::optional<std::string>(const std::string& grant)>;

    explicit HeldFiles(std::function<std::int64_t()> now_ms) : now_ms_(std::move(now_ms)) {}

    /**
     * Until drop(), or until no one read it for a quarter of an hour, or until the service has eight newer ones. `keeps`: what
     * goes when it goes. Throws std::runtime_error when the file cannot be read.
     */
    FileNote hold(const std::string& service, const std::string& path, std::shared_ptr<const void> keeps, Permit permit = {});
    void drop(const std::string& ref);

    struct Piece {
        std::string bytes;
        bool last = false;
        /** Set: there is no piece. */
        std::optional<std::string> refusal = {};
    };
    /** From the start, in order; `grant` counts for the first piece. */
    [[nodiscard]] Piece read(const std::string& service, const std::string& ref, std::uint64_t offset, const std::string& grant);

private:
    struct Held {
        std::string service;
        std::string path;
        std::uint64_t bytes = 0;
        std::shared_ptr<const void> keeps;
        Permit permit;
        std::int64_t used_ms = 0;
        bool opened = false;
    };
    /** Takes out what no one reads any more. The lock is held. */
    std::vector<Held> forget(const std::string& service, std::int64_t now);

    const std::function<std::int64_t()> now_ms_;
    std::mutex mutex_;
    std::map<std::string, Held> files_;
};

} // namespace excubitor::chain
