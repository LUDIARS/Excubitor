// Domain: dns-filter
#include "dnsfilter/message.hpp"

#include "netwatch/address.hpp"

#include <lapilli/text.hpp>

#include <algorithm>
#include <utility>

namespace excubitor::dnsfilter {
namespace {

constexpr std::size_t kHeader = 12;
constexpr std::size_t kLongestName = 255;
/** An answer that points in a circle ends here. */
constexpr int kMostPointers = 32;

std::uint16_t word(const Packet& packet, std::size_t at) { return static_cast<std::uint16_t>(packet[at] << 8 | packet[at + 1]); }

void put_word(Packet& packet, std::size_t at, unsigned value) {
    packet[at] = static_cast<std::uint8_t>(value >> 8);
    packet[at + 1] = static_cast<std::uint8_t>(value & 0xff);
}

struct Name {
    std::string text;
    /** Right after the name (after the pointer when there is one). */
    std::size_t end = 0;
};

/** Bytes above 0x7f become the two UTF-8 bytes of that code point (Buffer#toString('latin1')). */
void append_latin1(std::string& out, std::uint8_t byte) {
    if (byte < 0x80) {
        out += static_cast<char>(byte);
        return;
    }
    out += static_cast<char>(0xc0 | byte >> 6);
    out += static_cast<char>(0x80 | (byte & 0x3f));
}

std::optional<Name> read_name(const Packet& packet, std::size_t start, bool pointers) {
    Name name;
    std::optional<std::size_t> end;
    std::size_t at = start;
    std::size_t bytes = 0;
    for (int hops = 0; hops <= kMostPointers;) {
        if (at >= packet.size()) return std::nullopt;
        const std::size_t length = packet[at];
        if (length == 0) {
            name.end = end.value_or(at + 1);
            name.text = lapilli::text::ascii_lower(name.text);
            return name;
        }
        if ((length & 0xc0) == 0xc0) {
            if (!pointers || at + 1 >= packet.size()) return std::nullopt;
            if (!end) end = at + 2;
            at = (length & 0x3f) << 8 | packet[at + 1];
            ++hops;
            continue;
        }
        if ((length & 0xc0) != 0 || at + 1 + length > packet.size()) return std::nullopt;
        bytes += length + 1;
        if (bytes > kLongestName) return std::nullopt;
        if (!name.text.empty()) name.text += '.';
        for (std::size_t i = 0; i < length; ++i) append_latin1(name.text, packet[at + 1 + i]);
        at += 1 + length;
    }
    return std::nullopt;
}

} // namespace

QueryRead read_query(const Packet& packet) {
    if (packet.size() < kHeader) return {};
    const std::uint16_t flags = word(packet, 2);
    if ((flags & 0x8000) != 0) return {};  // an answer
    QueryRead out;
    out.id = word(packet, 0);
    if (word(packet, 4) != 1) return out;
    const auto name = read_name(packet, kHeader, false);
    if (!name || name->end + 4 > packet.size()) return out;
    out.query = Query{*out.id, flags >> 11 & 0x0f, name->text, word(packet, name->end), word(packet, name->end + 2), name->end + 4};
    return out;
}

Packet answer_with_code(const Packet& request, const Query& query, int code) {
    Packet out(request.begin(), request.begin() + static_cast<std::ptrdiff_t>(query.question_end));
    // An answer, opcode and "recursion desired" as asked, recursion available.
    put_word(out, 2, 0x8000u | (word(request, 2) & 0x7900u) | 0x0080u | static_cast<unsigned>(code));
    put_word(out, 4, 1);
    for (const std::size_t count : {6u, 8u, 10u}) put_word(out, count, 0);
    return out;
}

Packet header_with_code(std::uint16_t id, int code) {
    Packet out(kHeader, 0);
    put_word(out, 0, id);
    put_word(out, 2, 0x8080u | static_cast<unsigned>(code));
    return out;
}

UpstreamAnswer read_answer(const Packet& packet, const Query& query) {
    const auto refused = [](const char* why) { return UpstreamAnswer{0, {}, why}; };
    if (packet.size() < kHeader) return refused("ヘッダより短い");
    if (word(packet, 0) != query.id) return refused("ID が違う");
    const std::uint16_t flags = word(packet, 2);
    if ((flags & 0x8000) == 0) return refused("応答ではない (QR=0)");
    if (word(packet, 4) != 1) return refused("質問が 1 件ではない");
    const auto question = read_name(packet, kHeader, true);
    if (!question || question->end + 4 > packet.size()) return refused("質問を読めない");
    if (question->text != query.name || word(packet, question->end) != query.type || word(packet, question->end + 2) != query.qclass) {
        return refused("質問が問い合わせと違う");
    }
    UpstreamAnswer out;
    out.code = flags & 0x0f;
    std::size_t at = question->end + 4;
    for (int left = word(packet, 6); left > 0; --left) {
        const auto owner = read_name(packet, at, true);
        if (!owner || owner->end + 10 > packet.size()) return refused("回答を読めない");
        const int type = word(packet, owner->end);
        const std::size_t length = word(packet, owner->end + 8);
        const std::size_t data = owner->end + 10;
        if (data + length > packet.size()) return refused("回答が途中で切れている");
        if (type == 1 && length == 4) {
            std::string address;
            for (std::size_t i = 0; i < 4; ++i) address += (i == 0 ? "" : ".") + std::to_string(packet[data + i]);
            out.addresses.push_back(std::move(address));
        }
        if (type == 28 && length == 16) {
            netwatch::AddressBytes bytes{};
            std::copy_n(packet.begin() + static_cast<std::ptrdiff_t>(data), bytes.size(), bytes.begin());
            out.addresses.push_back(netwatch::format_ipv6(bytes));
        }
        at = data + length;
    }
    return out;
}

std::string type_name(int type) {
    static constexpr std::pair<int, const char*> kNames[] = {{1, "A"},     {2, "NS"},    {5, "CNAME"}, {6, "SOA"},   {12, "PTR"},   {15, "MX"},
                                                             {16, "TXT"}, {28, "AAAA"}, {33, "SRV"},  {64, "SVCB"}, {65, "HTTPS"}, {255, "ANY"}};
    for (const auto& [number, name] : kNames) {
        if (number == type) return name;
    }
    return "TYPE" + std::to_string(type);
}

} // namespace excubitor::dnsfilter
