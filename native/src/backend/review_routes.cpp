// Domain: http-api
#include "backend/review_routes.hpp"

#include "common/json_fields.hpp"
#include "common/node_path.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/text.hpp>

#include <algorithm>
#include <filesystem>
#include <set>

namespace excubitor::backend {
namespace {

namespace stdfs = std::filesystem;
using lapilli::Json;
using Names = std::set<std::string, lapilli::text::JsLess>;

constexpr std::size_t kMostBytes = 64 * 1024 * 1024;

bool is_digit(char c) { return c >= '0' && c <= '9'; }

bool is_repo(const std::string& name) {
    const auto letter = [](char c) { return is_digit(c) || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); };
    return !name.empty() && name.size() <= 64 && letter(name.front()) && name.find("..") == std::string::npos &&
           std::all_of(name.begin(), name.end(), [&letter](char c) { return letter(c) || c == '.' || c == '_' || c == '-'; });
}

/** 2026-01-02 */
bool is_date(const std::string& text) {
    if (text.size() != 10) return false;
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (i == 4 || i == 7 ? text[i] != '-' : !is_digit(text[i])) return false;
    }
    return true;
}

bool is_review(const std::string& name) {
    static constexpr const char* kFiles[] = {"REVIEW.md",           "REVIEW_DESIGN.md",           "REVIEW_VULNERABILITY.md",
                                             "REVIEW_IMPLEMENTATION.md", "REVIEW_MISSING_FEATURES.md", "REVIEW_QUALITY.md"};
    return std::any_of(std::begin(kFiles), std::end(kFiles), [&name](const char* file) { return name == file; });
}

/** The folders in `folder` whose name is accepted. */
Names folders_in(const stdfs::path& folder, bool (*accepts)(const std::string&), const char* below = nullptr) {
    Names out;
    std::error_code ec;
    for (stdfs::directory_iterator entry(folder, ec), end; !ec && entry != end; entry.increment(ec)) {
        const std::string name = lapilli::fs::to_utf8(entry->path().filename());
        std::error_code not_there;
        if (accepts(name) && stdfs::is_directory(below == nullptr ? entry->path() : entry->path() / below, not_there)) out.insert(name);
    }
    return out;
}

class Reviews {
public:
    explicit Reviews(const std::string& ars_root) : root_(node_path::resolve(ars_root)) {}

    [[nodiscard]] LocalResponse list() const {
        Json items = Json::array();
        for (const std::string& repo : folders_in(lapilli::fs::from_utf8(root_), is_repo, "review")) {
            const Json latest = read_latest(repo);
            const auto field = [&latest](const char* key, Json otherwise) {
                const Json* value = fields::member(latest, key);
                return value == nullptr ? otherwise : *value;
            };
            Json item = Json::object();
            item["repo"] = repo;
            item["latest_date"] = field("date", nullptr);
            item["weighted_score"] = field("weighted_score", nullptr);
            item["critical_count"] = field("critical_count", 0);
            item["high_count"] = field("high_count", 0);
            item["fix_pr"] = field("fix_pr", nullptr);
            items.push_back(std::move(item));
        }
        return json_response(Json{{"items", std::move(items)}, {"root", root_}});
    }

    [[nodiscard]] LocalResponse repo(const ApiRequest& request) const {
        const std::string name = request.param("repo");
        if (!is_repo(name)) return json_response(Json{{"error", "invalid repo"}}, 400);
        const Names dates = folders_in(folder_of(name), is_date);
        return json_response(Json{{"repo", name}, {"dates", std::vector<std::string>(dates.rbegin(), dates.rend())}, {"latest", read_latest(name)}});
    }

    [[nodiscard]] LocalResponse file(const ApiRequest& request) const {
        const std::string name = request.param("repo");
        const std::string date = request.param("date");
        const std::string file = request.param("file");
        if (!is_repo(name) || !is_date(date) || !is_review(file)) return json_response(Json{{"error", "invalid path"}}, 400);
        const auto path = folder_of(name) / date / file;
        std::error_code ec;
        if (!stdfs::exists(path, ec)) return json_response(Json{{"error", "not_found"}}, 404);
        LocalResponse response;
        response.content_type = "text/markdown; charset=utf-8";
        response.body = lapilli::text::sanitize_utf8(lapilli::fs::read_file_or_throw(path, kMostBytes));
        return response;
    }

private:
    [[nodiscard]] stdfs::path folder_of(const std::string& repo) const { return lapilli::fs::from_utf8(root_) / repo / "review"; }

    /** latest.json; null when it is not there or broken. */
    [[nodiscard]] Json read_latest(const std::string& repo) const {
        const auto found = lapilli::fs::read_file(folder_of(repo) / "latest.json", kMostBytes);
        return lapilli::json::try_parse(found.bytes, {}, nullptr).value_or(Json());
    }

    std::string root_;
};

} // namespace

void add_review_routes(ApiRouter& router, const std::string& ars_root) {
    const Reviews reviews(ars_root);
    router.add("GET", "/api/v1/reviews", [reviews](const ApiRequest&) { return reviews.list(); });
    router.add("GET", "/api/v1/reviews/:repo", [reviews](const ApiRequest& request) { return reviews.repo(request); });
    router.add("GET", "/api/v1/reviews/:repo/:date/:file", [reviews](const ApiRequest& request) { return reviews.file(request); });
}

} // namespace excubitor::backend
