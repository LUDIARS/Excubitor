// Domain: cross-service-logging
#include "notify/discord_messages.hpp"

#include "common/text_scan.hpp"

#include <lapilli/text.hpp>

#include <string_view>

namespace excubitor::notify {
namespace {

std::u16string trim_end(std::u16string text) {
    while (!text.empty() && text_scan::is_space(text.back())) text.pop_back();
    return text;
}

std::vector<std::u16string> split_block(std::u16string remaining, std::size_t limit) {
    std::vector<std::u16string> chunks;
    while (remaining.size() > limit) {
        std::size_t at = remaining.rfind(u'\n', limit);
        if (at == std::u16string::npos || at == 0) at = remaining.rfind(u' ', limit);
        if (at == std::u16string::npos || at == 0) at = limit;
        chunks.push_back(trim_end(remaining.substr(0, at)));
        remaining = remaining.substr(text_scan::skip_while(remaining, at, text_scan::is_space));
    }
    if (!remaining.empty()) chunks.push_back(std::move(remaining));
    return chunks;
}

} // namespace

std::vector<std::string> split_discord_block(const std::string& block, std::size_t limit) {
    std::vector<std::string> out;
    for (const auto& chunk : split_block(lapilli::text::to_utf16(block), limit)) out.push_back(lapilli::text::to_utf8(chunk));
    return out;
}

std::vector<std::string> pack_discord_messages(const std::vector<std::string>& blocks, std::size_t limit) {
    std::vector<std::string> messages;
    std::u16string current;
    for (const auto& whole : blocks) {
        for (auto& block : split_block(lapilli::text::to_utf16(whole), limit)) {
            if (current.empty()) {
                current = std::move(block);
            } else if (current.size() + 2 + block.size() <= limit) {
                current += u"\n\n" + block;
            } else {
                messages.push_back(lapilli::text::to_utf8(current));
                current = std::move(block);
            }
        }
    }
    if (!current.empty()) messages.push_back(lapilli::text::to_utf8(current));
    return messages;
}

std::string escape_discord(const std::string& value) {
    constexpr std::string_view kSpecial = "\\`*_{}[]()<>#+-.!|";
    std::string out;
    for (const char c : value) {
        if (kSpecial.find(c) != std::string_view::npos) out += '\\';
        out += c;
    }
    return out;
}

} // namespace excubitor::notify
