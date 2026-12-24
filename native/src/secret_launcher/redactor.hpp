// Domain: secret-launcher
// @spec native exe へ秘密を渡す起動ラッパー
// Takes secret values out of what a started program prints (src/secret-launcher/redactor.ts), so that one that echoes its
// settings cannot put a password into a log.
#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace excubitor::secret_launcher {

inline constexpr const char* kRedacted = "[REDACTED]";

class Redactor {
public:
    explicit Redactor(std::vector<std::string> secrets);

    [[nodiscard]] std::string redact(std::string text) const;

    /** Text that comes in pieces: a secret cut in two is found too. */
    class Stream {
    public:
        explicit Stream(const Redactor& owner) : owner_(&owner) {}
        /** What may be shown now; the rest waits for more. */
        std::string take(std::string_view bytes);
        /** What still waited. */
        std::string end();

    private:
        const Redactor* owner_;
        std::string carry_;
    };

private:
    /** How much of the text's end may be the beginning of a secret. */
    [[nodiscard]] std::size_t pending_tail(std::string_view text) const;

    /** The longest first. */
    std::vector<std::string> values_;
};

} // namespace excubitor::secret_launcher
