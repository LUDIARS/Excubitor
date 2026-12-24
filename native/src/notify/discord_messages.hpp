// Domain: cross-service-logging
// Discord texts within its limit of 2,000 characters a message (src/notify/discord-messages.ts), counted in
// UTF-16 units and with some room left.
#pragma once

#include <cstddef>
#include <string>
#include <vector>

namespace excubitor::notify {

inline constexpr std::size_t kDiscordMessageLimit = 1900;

/** splitDiscordBlock: cut at a line end, else a space, else at the limit; nothing but white space is lost. */
std::vector<std::string> split_discord_block(const std::string& block, std::size_t limit = kDiscordMessageLimit);
/** packDiscordMessages: the blocks with an empty line between them, in as few messages as they fit. */
std::vector<std::string> pack_discord_messages(const std::vector<std::string>& blocks, std::size_t limit = kDiscordMessageLimit);
/** escapeDiscord: its formatting characters with a backslash. */
std::string escape_discord(const std::string& value);

} // namespace excubitor::notify
