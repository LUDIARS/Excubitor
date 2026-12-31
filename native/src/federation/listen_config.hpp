// Domain: federation
#pragma once
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace excubitor::federation {
struct Address { std::string host; int port; };
struct Range { std::string network; int prefix; bool ipv6; };
struct Config {
    enum class State { off, invalid, configured };
    State state = State::off;
    std::vector<Address> addresses;
    std::vector<Range> allow;
};
// Literal addresses only. Never resolves names, opens sockets or reads the environment.
Config parse_listen(std::string_view listen, std::string_view allow, std::optional<int> port);
}
