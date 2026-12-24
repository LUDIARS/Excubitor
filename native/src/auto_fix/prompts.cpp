// Domain: auto-fix
// @spec Excubitor の C++ 移行 (native/) / 段6c で変えたもの
#include "auto_fix/prompts.hpp"

#include "common/json_fields.hpp"

#include <boost/regex.hpp>
#include <lapilli/text.hpp>

#include <algorithm>
#include <array>

namespace excubitor::auto_fix {
namespace {

/** promptMaxChars (16000) less the room for the words around the log. */
constexpr long long kLogUnits = 14000;

std::string lines(const std::vector<std::string>& all) {
    std::string text;
    for (std::size_t i = 0; i < all.size(); ++i) text += (i == 0 ? "" : "\n") + all[i];
    return text;
}

std::vector<std::string> nul_separated(const std::string& output) {
    std::vector<std::string> items;
    for (std::size_t start = 0; start < output.size();) {
        const std::size_t end = std::min(output.find('\0', start), output.size());
        items.push_back(output.substr(start, end - start));
        start = end + 1;
    }
    return items;
}

} // namespace

std::string repair_prompt(const Problem& problem, const std::string& branch) {
    const auto* settings = fields::member(problem.service, "auto_fix");
    const lapilli::Json none = lapilli::Json::object();
    const lapilli::Json& fix = settings ? *settings : none;
    const std::string code = fields::text_or_empty(problem.service, "code");
    const std::string guidance = fields::text_or_empty(fix, "prompt_extra");
    const std::string pull_request = !fields::boolean(fix, "create_pr").value_or(true)
        ? " do NOT open a PR."
        : std::string(" open a") + (fields::boolean(fix, "pr_draft").value_or(true) ? " draft" : "") + " PR with title \"auto-fix(" + code + "): <summary>\".";
    return lines({
        "You are an automated repair agent invoked by Excubitor.",
        "Service: " + code + " (" + fields::text_or_empty(problem.service, "name") + ")",
        "Working directory: this directory",
        "Branch already switched to: " + branch,
        "",
        "## Error",
        "",
        problem.summary,
        "",
        "```",
        lapilli::text::js_slice(problem.log_excerpt, -kLogUnits),
        "```",
        "",
        "## Task",
        "",
        "1. Diagnose the root cause from the log.",
        "2. Apply the SMALLEST possible fix in this directory (do not refactor beyond what is needed).",
        "3. Commit the change with a clear message.",
        "4. Push to origin and" + pull_request,
        "5. Print a short summary of what you changed and why.",
        "",
        "## Hard rules (must obey strictly)",
        "",
        "- Make the SMALLEST possible diff. Touch only files directly required to fix the error.",
        "- DO NOT create backup files. Forbidden patterns (case-insensitive): `*.bak`, `*.bak.*`, `*.orig`, `*.before-*`, `*.backup`, `*~`.",
        "- DO NOT touch `.env`, `.env.*`, or any file containing secrets, tokens, passwords, OAuth client secrets, API keys, certificates, or private keys (`*.pem`, `*.key`, `*.p12`).",
        "- DO NOT include secret values in any commit. GitHub secret-scanning will block the push and the fix will fail.",
        "- If you have already created any such file in this branch, REMOVE it with `git rm` and `rm` before committing.",
        "- If the only viable fix requires editing `.env` or committing secrets, STOP. Do not commit. Print \"REQUIRES_HUMAN: <reason>\" and exit non-zero so a human can take over.",
        "Do NOT delete or rewrite unrelated files. Stay strictly within the scope of fixing the reported error." +
            (guidance.empty() ? std::string() : "\n\nAdditional guidance:\n" + guidance),
    });
}

std::string investigation_prompt(const Problem& problem) {
    return lines({
        "You are a READ-ONLY diagnostic agent invoked by Excubitor.",
        "Service: " + fields::text_or_empty(problem.service, "code") + " (" + fields::text_or_empty(problem.service, "name") + ")",
        "Working directory: this directory",
        "",
        "## Error",
        "",
        problem.summary,
        "",
        "```",
        lapilli::text::js_slice(problem.log_excerpt, -kLogUnits),
        "```",
        "",
        "## Task",
        "",
        "Diagnose the root cause of this error. **Do NOT modify any files.** **Do NOT run git commands.** **Do NOT execute shell commands that change state.** Reading files / grep / ls is fine.",
        "",
        "Output a structured analysis in this exact format (Japanese for narrative, English for paths / code):",
        "",
        "### Root cause",
        "(2-3 sentences identifying what is wrong)",
        "",
        "### Affected files",
        "(bullet list of file paths relevant to the issue, with a brief reason for each; use `code` for paths)",
        "",
        "### Suggested fix",
        "(brief description of the smallest fix; do NOT apply it. Include the proposed diff in a unified-diff fenced block if helpful.)",
        "",
        "### Confidence",
        "high / medium / low, and why (1-2 sentences)",
        "",
        "Be concise. Total under 800 words.",
    });
}

std::vector<std::string> unsafe_files(const std::vector<std::string>& files) {
    static const std::vector<boost::regex> kPatterns = [] {
        std::vector<boost::regex> patterns;
        for (const char* pattern : {
                 R"((^|/)\.env(\..+)?\z)", R"(\.bak(\..*)?\z)", R"(\.orig\z)", R"(\.backup\z)", R"(\.before-.+)", R"((^|/)[^/]+~\z)", R"(\.pem\z)",
                 R"(\.key\z)", R"(\.p12\z)", R"((^|/)credentials?(\.json|\.yaml|\.yml)?\z)", R"((^|/)secrets?(\.json|\.yaml|\.yml)?\z)"}) {
            patterns.emplace_back(pattern, boost::regex::perl | boost::regex::icase);
        }
        return patterns;
    }();
    std::vector<std::string> unsafe;
    for (const std::string& file : files) {
        if (std::any_of(kPatterns.begin(), kPatterns.end(), [&file](const boost::regex& pattern) { return boost::regex_search(file, pattern); })) unsafe.push_back(file);
    }
    return unsafe;
}

std::vector<std::string> status_paths(const std::string& output) {
    std::vector<std::string> paths;
    const auto items = nul_separated(output);
    for (std::size_t i = 0; i < items.size(); ++i) {
        const std::string& item = items[i];
        if (item.size() < 4) continue;
        paths.push_back(item.substr(3));
        // A rename or a copy: the old name follows on its own.
        if (item.find_first_of("RC") < 2) ++i;
    }
    return paths;
}

std::vector<std::string> name_paths(const std::string& output) {
    std::vector<std::string> paths = nul_separated(output);
    paths.erase(std::remove(paths.begin(), paths.end(), std::string()), paths.end());
    return paths;
}

} // namespace excubitor::auto_fix
