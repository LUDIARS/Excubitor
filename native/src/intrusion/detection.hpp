// Domain: intrusion
// What is looked at in one request from outside and what makes it suspicious (src/intrusion/detection.ts, decision.ts,
// foreign-country-exemption.ts, foreign-country-sources.ts): where it says it comes from, paths nobody asks for honestly, and
// how often one address asks. Fixed rules only; nothing of the request is ever run as one.
#pragma once

#include "intrusion/config.hpp"
#include "netwatch/address.hpp"

#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace excubitor::intrusion {

struct Decision {
    /** gateway or upstream */
    std::string source;
    /** allow, deny or observe */
    std::string action;
    std::string reason;
};

struct Access {
    std::string service;
    std::string hostname;
    std::string client_ip;
    /** As Cloudflare says; "T1" is Tor, "XX" unknown. */
    std::string country;
    /** Without the query. */
    std::string path;
    std::string method;
    long long at = 0;
    std::string request_id;
    std::optional<std::string> cf_ray;
    /** The route's paths other countries may reach, and whether the caller sent one of the headers that go with them. */
    std::vector<std::string> foreign_paths;
    bool foreign_header = false;
    /** The same for the callers known by their addresses. */
    std::vector<std::string> source_paths;
    bool source_matched = false;
    /** What a service's own policy noted when it came in; goes to the record of its answer. */
    std::optional<Decision> noted;
};

/** The path as a server would read it: up to three rounds of decoding; nullopt when it cannot be decoded. */
std::optional<std::string> decode_path(const std::string& path);
/** The prefix itself or what is under it. */
bool under_prefix(const std::vector<std::string>& prefixes, const std::string& decoded);
/** Address ranges that were checked by the settings. */
std::vector<netwatch::CidrRange> compile_ranges(const std::vector<std::string>& cidrs);
bool in_ranges(const std::vector<netwatch::CidrRange>& ranges, const std::string& address);

/** What a request that went through is recorded as: from an allowed country, or let in by an exception. */
std::string forwarded_reason(const std::vector<std::string>& allowed_countries, const Access& access);
/** static, root, api or other: the path itself may hold secrets. */
std::string route_category(const std::string& path);
/** The country as it may be recorded: two letters, "T1" or "unknown". */
std::string country_label(const std::string& country);

/** Not safe for use by several threads at once. */
class Detector {
public:
    explicit Detector(const Config& config);
    /** Why the request is refused. A service with its own policy counts requests itself. */
    std::optional<std::string> inspect(const Access& access, bool own_policy = false);
    /** Too many refused sign-ins of one address. */
    std::optional<std::string> response(const Access& access, long long at, int status);

private:
    struct Counter {
        long long start = 0;
        long long requests = 0;
        long long failures = 0;
    };
    /** Null when there are too many addresses to keep count of. */
    Counter* counter(const Access& access, long long at);

    std::vector<std::string> allowed_countries_;
    long long requests_per_minute_;
    long long auth_failures_per_minute_;
    std::unordered_map<std::string, Counter> clients_;
};

} // namespace excubitor::intrusion
