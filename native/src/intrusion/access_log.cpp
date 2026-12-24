// Domain: intrusion
#include "intrusion/access_log.hpp"

#include "common/json_fields.hpp"
#include "common/node_path.hpp"
#include "common/private_file.hpp"
#include "process/process_log.hpp"

#include <lapilli/crypto.hpp>
#include <lapilli/json.hpp>
#include <lapilli/text.hpp>

#include <regex>
#include <stdexcept>

namespace excubitor::intrusion {
namespace {

constexpr long long kIdleMs = 30 * 60000;
constexpr std::size_t kMostVisitors = 10000;

std::string day_of(long long at) { return process::iso_time(at).substr(0, 10); }

std::string clean(const std::string& text, long long most) {
    std::string out;
    for (const char c : text) {
        const auto code = static_cast<unsigned char>(c);
        if (code >= 0x20 && code != 0x7f) out += c;
    }
    return lapilli::text::js_slice(out, 0, most);
}

Json line_of(long long at, const std::string& service, const std::string& message, Json ctx) {
    Json line = Json::object();
    line["ts"] = at;
    line["level"] = "info";
    line["service"] = service;
    line["channel"] = "app";
    line["msg"] = message;
    line["ctx"] = std::move(ctx);
    return line;
}

} // namespace

EvidenceLog::EvidenceLog(const std::string& logs_root) : folder_(node_path::join(logs_root, "excubitor-intrusion")) { create_private_folder(folder_); }

void EvidenceLog::write(const Access& access, int status, const Decision& decision) const {
    const std::string day = day_of(access.at);
    Json ctx = Json::object();
    ctx["evt"] = "security_access";
    ctx["service"] = access.service;
    ctx["hostname"] = access.hostname;
    ctx["country"] = country_label(access.country);
    ctx["method"] = lapilli::text::js_slice(access.method, 0, 16);
    ctx["status"] = status;
    ctx["decision"] = decision.action;
    ctx["decision_source"] = decision.source;
    ctx["reason"] = decision.reason;
    ctx["route_category"] = route_category(access.path);
    ctx["request_id"] = access.request_id;
    ctx["cf_ray"] = fields::or_null(access.cf_ray);
    ctx["client_hash"] = lapilli::crypto::sha256_hex(day + ":" + access.client_ip);
    append_private_file(node_path::join(folder_, day + ".jsonl"),
                        lapilli::json::stringify(line_of(access.at, "excubitor-intrusion", "public ingress access", std::move(ctx))) + "\n");
}

Visitor visitor_of(const std::string& cf_ray, const std::string& user_agent, const std::string& accept_language) {
    static const std::regex kRay("^[a-fA-F0-9]{16,32}-[a-zA-Z]{3}$");
    const std::string ray = clean(cf_ray, 64);
    Visitor out;
    if (std::regex_match(ray, kRay)) out.cf_ray = ray;
    out.user_agent = clean(user_agent, 1024);
    out.accept_language = clean(accept_language, 256);
    return out;
}

std::string UserAccessLog::status() const {
    std::lock_guard lock(mutex_);
    return failed_ ? "failed" : "healthy";
}

void UserAccessLog::record(const Access& access, const Visitor& visitor) {
    const std::string day = day_of(access.at);
    Json who = Json::array();
    for (const std::string& part : {day, access.client_ip, visitor.user_agent, visitor.accept_language}) who.push_back(part);
    const std::string visitor_hash = lapilli::crypto::sha256_hex(lapilli::json::stringify(who));
    const std::string key = access.service + "\n" + visitor_hash;
    std::lock_guard lock(mutex_);
    const long long* seen = visits_.find(key);
    if (seen == nullptr || access.at < *seen || access.at - *seen >= kIdleMs) {
        const std::string stream = "excubitor-user-access-" + access.service;
        Json ctx = Json::object();
        ctx["evt"] = "user_access";
        ctx["service"] = access.service;
        ctx["hostname"] = access.hostname;
        ctx["country"] = country_label(access.country);
        ctx["client_hash"] = lapilli::crypto::sha256_hex(day + ":" + access.client_ip);
        ctx["visitor_hash"] = visitor_hash;
        ctx["identity_basis"] = "ip_user_agent_language";
        ctx["cf_ray"] = fields::or_null(visitor.cf_ray);
        ctx["user_agent"] = visitor.user_agent;
        ctx["accept_language"] = visitor.accept_language;
        try {
            write_(stream, day, lapilli::json::stringify(line_of(access.at, stream, "first user access in visit", std::move(ctx))) + "\n");
            failed_ = false;
        } catch (const std::exception&) {
            // The request goes on; the next one tries again.
            failed_ = true;
            warn_("user access log write failed; next access will retry");
            return;
        }
    }
    visits_.put(key, access.at);
    visits_.keep_newest(kMostVisitors);
}

UserAccessLog::Write write_under(const std::string& logs_root) {
    return [logs_root](const std::string& service, const std::string& day, const std::string& line) {
        static const std::regex kStream("^excubitor-user-access-[a-z0-9_-]{1,64}$");
        if (!std::regex_match(service, kStream)) throw std::runtime_error("invalid user access stream");
        const std::string folder = node_path::join(logs_root, service);
        create_private_folder(folder);
        append_private_file(node_path::join(folder, day + ".jsonl"), line);
    };
}

} // namespace excubitor::intrusion
