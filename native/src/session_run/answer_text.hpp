// Domain: session-run
#pragma once

#include <lapilli/json.hpp>

#include <optional>
#include <string>

namespace excubitor::session_run {

/** Bytes of UTF-8 that go to the ledger with a result; the rest of a longer answer stays on GitHub. */
inline constexpr std::size_t kMaxAnswerText = 64u << 10;

/**
 * The answer.md that a product left in its folder, as the ledger takes it (`answer` of a finish): `{text, bytes, cut}`, or `{problem}`
 * when it cannot be shown. Nullopt when there is none. Only for people to read; throws nothing.
 */
std::optional<lapilli::Json> answer_in(const std::string& files_dir);

} // namespace excubitor::session_run
