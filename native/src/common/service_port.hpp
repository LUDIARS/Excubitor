// Domain: shared-primitives
#pragma once
#include <charconv>
#include <optional>
#include <stdexcept>
#include <string>

namespace excubitor {
inline int required_service_port(const std::optional<std::string>& text) {
    if (!text || text->empty()) throw std::invalid_argument("EXCUBITOR_PORT required (or --port)");
    unsigned value{};
    const auto end=text->data()+text->size();
    const auto result=std::from_chars(text->data(),end,value);
    if (result.ec!=std::errc{} || result.ptr!=end || value<1 || value>65535)
        throw std::invalid_argument("invalid EXCUBITOR_PORT (expected 1..65535)");
    return static_cast<int>(value);
}
}
