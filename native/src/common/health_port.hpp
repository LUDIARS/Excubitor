// Domain: shared-primitives
#pragma once
#include "common/service_port.hpp"
#include <lapilli/url.hpp>
#include <string_view>

namespace excubitor {
// The parser normalizes explicit standard ports away, so verify the original
// authority as well. Never accept a port from a path, credentials or query.
inline int explicit_health_port(std::string_view url) {
    constexpr auto error="health.url requires an explicit HTTP(S) port";
    if ((!url.starts_with("http://") && !url.starts_with("https://")) ||
        url.find_first_of("\\\r\n\t ")!=url.npos) throw std::invalid_argument(error);
    auto authority=url.substr(url.find("://")+3);
    authority=authority.substr(0,authority.find_first_of("/?#"));
    const auto colon=authority.rfind(':');
    if (colon==authority.npos || authority.find('@')!=authority.npos) throw std::invalid_argument(error);
    const auto parsed=lapilli::url::parse(url);
    if (!parsed || !parsed->effective_port() ||
        authority.substr(colon+1)!=std::to_string(parsed->effective_port())) throw std::invalid_argument(error);
    return parsed->effective_port();
}
}
