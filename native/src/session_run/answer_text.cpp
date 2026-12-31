// Domain: session-run
#include "session_run/answer_text.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/text.hpp>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>

namespace excubitor::session_run {

using lapilli::Json;

namespace {

constexpr const char* kAnswer = "answer.md";
constexpr const char* kUnseen = "\xEF\xBF\xBD";

/** Cut where a character begins. */
bool cut_to(std::string& text, std::size_t most) {
    if (text.size() <= most) return false;
    while (most > 0 && (static_cast<unsigned char>(text[most]) & 0xC0) == 0x80) --most;
    text.resize(most);
    return true;
}

/** The ledger takes lines and tabs only. */
std::string without_controls(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    for (const char c : text) {
        if (c == '\r') continue;
        if (static_cast<unsigned char>(c) < 0x20 && c != '\n' && c != '\t') out += kUnseen;
        else out += c;
    }
    return out;
}

} // namespace

std::optional<Json> answer_in(const std::string& files_dir) {
    namespace fs = std::filesystem;
    if (files_dir.empty()) return std::nullopt;
    try {
        const auto path = lapilli::fs::from_utf8(files_dir) / kAnswer;
        const auto status = fs::symlink_status(path);
        if (!fs::exists(status)) return std::nullopt;
        // A link could name a file that the product was never asked for.
        if (!fs::is_regular_file(status)) return Json{{"problem", "unreadable"}};
        const auto bytes = fs::file_size(path);
        std::ifstream file(path, std::ios::binary);
        std::string text(static_cast<std::size_t>(std::min<std::uintmax_t>(bytes, kMaxAnswerText + 1)), '\0');
        if (!file.read(text.data(), static_cast<std::streamsize>(text.size()))) return Json{{"problem", "unreadable"}};
        bool cut = cut_to(text, kMaxAnswerText);
        if (!lapilli::text::is_valid_utf8(text) || text.find('\0') != std::string::npos) return Json{{"problem", "not_text"}};
        text = without_controls(text);
        cut = cut_to(text, kMaxAnswerText) || cut;
        return Json{{"text", std::move(text)}, {"bytes", bytes}, {"cut", cut}};
    } catch (const std::exception&) {
        return Json{{"problem", "unreadable"}};
    }
}

} // namespace excubitor::session_run
