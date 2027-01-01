// Domain: federation
// @spec federation-mesh — 
#include "operations/request.hpp"

#include "common/body_reader.hpp"

#include <lapilli/text.hpp>

#include <algorithm>

namespace excubitor::operations {
namespace {

const std::vector<std::string>& all_actions() {
    static const std::vector<std::string> kActions{"update",      "restart",     "deploy",             "reflect",
                                                   "start",       "stop",        "stash",              "bootstrap",
                                                   "data-export", "data-import", kConcordiaSiteAction, kBuildAction};
    return kActions;
}

bool is_letter_or_digit(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'); }

/** [A-Za-z0-9][A-Za-z0-9_-]* */
bool is_plain_name(std::string_view text) {
    return !text.empty() && is_letter_or_digit(text.front()) &&
           std::all_of(text.begin(), text.end(), [](char c) { return is_letter_or_digit(c) || c == '_' || c == '-'; });
}

/** Concordia's own rule for a site id. */
bool is_site_id(const std::string& text) {
    const auto lower_or_digit = [](char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'); };
    return text.size() >= 2 && text.size() <= 64 && lower_or_digit(text.front()) &&
           std::all_of(text.begin(), text.end(), [&](char c) { return lower_or_digit(c) || c == '-'; });
}

std::optional<Target> read_target(fields::BodyReader& body) {
    const Json* value = body.given("target");
    if (value == nullptr || !value->is_object()) {
        body.wrong_type_of("target", "object");
        return std::nullopt;
    }
    const auto kind = value->find("kind");
    const std::string name = kind != value->end() && kind->is_string() ? kind->get<std::string>() : "";
    if (name == "excubitor") return Target{true, ""};
    if (name != "service") {
        body.field_error("target", "Invalid discriminator value. Expected 'service' | 'excubitor'");
        return std::nullopt;
    }
    fields::BodyReader inner(*value);
    const auto code = inner.text("code", {.min = 1, .max = 200});
    body.nested("target", inner);
    return code ? std::optional(Target{false, *code}) : std::nullopt;
}

/** An optional strict object: `read` takes its fields. */
template <typename Read>
std::optional<Json> read_options(fields::BodyReader& body, const char* key, const std::vector<std::string>& keys, Read read) {
    const Json* value = body.given(key);
    if (value == nullptr) return std::nullopt;
    fields::BodyReader inner(*value);
    Json out = Json::object();
    if (value->is_object()) read(inner, out);
    inner.strict(keys);
    if (value->is_object()) body.nested(key, inner);
    else body.wrong_type_of(key, "object");
    return out;
}

} // namespace

Json Target::json() const {
    Json out = Json::object();
    out["kind"] = self ? "excubitor" : "service";
    if (!self) out["code"] = code;
    return out;
}

Json Request::json() const {
    Json out = Json::object();
    out["target"] = target.json();
    out["action"] = action;
    if (bootstrap) out["bootstrap"] = *bootstrap;
    if (data) out["data"] = *data;
    if (federation_site) out["federation_site"] = *federation_site;
    return out;
}

bool is_bootstrap_repository(const std::string& repository) {
    constexpr std::string_view kOwner = "LUDIARS/";
    if (repository == "VGA-GLAB/GLAB-Hub" || repository == "VGA-GLAB/Amicii") return true;
    return repository.starts_with(kOwner) && is_plain_name(std::string_view(repository).substr(kOwner.size()));
}

std::string bootstrap_checkout_name(const std::string& repository) {
    return repository == "VGA-GLAB/GLAB-Hub" ? "GLAB" : repository.substr(repository.find('/') + 1);
}

bool is_artifact_name(const std::string& name) { return name.size() <= 80 && is_plain_name(name); }

bool is_sha256(const std::string& text) {
    return text.size() == 64 && std::all_of(text.begin(), text.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

std::variant<Request, Json> parse_request(const Json& document) {
    fields::BodyReader body(document);
    if (!document.is_object()) return body.flatten();
    Request request;
    const auto target = read_target(body);
    const auto action = body.choice("action", all_actions());
    request.bootstrap = read_options(body, "bootstrap", {"repository", "start"}, [](fields::BodyReader& inner, Json& out) {
        const auto repository = inner.text("repository");
        if (repository && !is_bootstrap_repository(*repository)) inner.field_error("repository", "Invalid");
        out["repository"] = repository.value_or("");
        out["start"] = inner.optional_boolean("start").value_or(true);
    });
    request.data = read_options(body, "data", {"artifact", "sha256"}, [](fields::BodyReader& inner, Json& out) {
        const auto artifact = inner.text("artifact");
        if (artifact && !is_artifact_name(*artifact)) inner.field_error("artifact", "Invalid");
        out["artifact"] = artifact.value_or("");
        const auto sha256 = inner.optional_text("sha256");
        if (sha256 && !is_sha256(*sha256)) inner.field_error("sha256", "Invalid");
        if (sha256) out["sha256"] = *sha256;
    });
    request.federation_site = read_options(body, "federation_site", {"hq_url", "site_id", "token"}, [](fields::BodyReader& inner, Json& out) {
        const auto url = inner.text("hq_url", {.trim = true, .min = 1, .max = 500});
        if (url && !url->starts_with("ws://") && !url->starts_with("wss://")) inner.field_error("hq_url", "hq_url must be ws:// or wss://");
        out["hq_url"] = url.value_or("");
        const auto site = inner.text("site_id");
        if (site && !is_site_id(*site)) inner.field_error("site_id", "Invalid");
        out["site_id"] = site.value_or("");
        out["token"] = inner.text("token", {.trim = true, .min = 1, .max = 500}).value_or("");
    });
    if (body.aborted() || !target || !action) return body.flatten();

    request.target = *target;
    request.action = *action;
    const auto refuse_unless = [&body](bool good, const char* message) {
        if (!good) body.form_error(message);
    };
    const bool bootstrap = request.action == "bootstrap";
    const bool moves_data = request.action == "data-export" || request.action == "data-import";
    const bool site = request.action == kConcordiaSiteAction;
    const auto is_service = [&request](const char* code) { return !request.target.self && request.target.code == code; };
    refuse_unless(!bootstrap || request.bootstrap, "bootstrap options required for bootstrap");
    refuse_unless(!request.bootstrap || bootstrap || request.action == "update" || request.action == "deploy",
                  "bootstrap options are only for bootstrap / update / deploy");
    refuse_unless(moves_data == request.data.has_value(), "data options required only for data operations");
    const bool has_digest = request.data && request.data->contains("sha256") && !(*request.data)["sha256"].get<std::string>().empty();
    refuse_unless(request.action != "data-import" || has_digest, "import requires sha256");
    refuse_unless(site == request.federation_site.has_value(), "federation_site options required only for concordia-federation-site");
    refuse_unless(!site || is_service(kConcordiaService), "concordia-federation-site targets service concordia only");
    refuse_unless(request.action != kBuildAction || is_service(kBuildService), "revisor-build targets service revisor only");
    if (!body.ok()) return body.flatten();
    return request;
}

Scope scope_of(const Target& target, const std::string& action) {
    return {action == kConcordiaSiteAction ? "hq-config" : "operation:" + action, "service:" + (target.self ? std::string(kSelfService) : target.code)};
}

} // namespace excubitor::operations
