// Domain: dns-filter
// The parts of a DNS message (RFC 1035) a filter in between needs (src/dnsfilter/dns-message.ts): the one question of a
// query, answers with only a code, and the addresses of an answer after checking that it belongs to the query. The query
// itself goes on unchanged.
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace excubitor::dnsfilter {

using Packet = std::vector<std::uint8_t>;

inline constexpr int kNoError = 0;
inline constexpr int kFormatError = 1;
inline constexpr int kServerFailure = 2;
inline constexpr int kNameUnknown = 3;
inline constexpr int kNotImplemented = 4;

struct Query {
    std::uint16_t id = 0;
    int opcode = 0;
    /** Lower case, without the last dot; the root is empty. */
    std::string name;
    int type = 0;
    int qclass = 0;
    /** Where the question ends; an answer copies up to here. */
    std::size_t question_end = 0;
};

struct QueryRead {
    /** Unset: malformed. */
    std::optional<Query> query;
    /** Malformed, but with a header that can be answered. */
    std::optional<std::uint16_t> id;
};
QueryRead read_query(const Packet& packet);

/** The question with this code and no answer. */
Packet answer_with_code(const Packet& request, const Query& query, int code);
/** For a query whose question cannot be read. */
Packet header_with_code(std::uint16_t id, int code);

struct UpstreamAnswer {
    int code = 0;
    /** Every A and AAAA in the answer, behind a CNAME too. */
    std::vector<std::string> addresses;
    /** Set when this is no answer to the query. */
    std::string refusal;
};
UpstreamAnswer read_answer(const Packet& packet, const Query& query);

/** "A", "AAAA", ... or "TYPE<number>". */
std::string type_name(int type);

} // namespace excubitor::dnsfilter
