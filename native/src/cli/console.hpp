// Domain: operator-cli
// @spec Excubitor の C++ 移行 (native/) / 段6g で変えたもの
// What the commands of ex-native share: their options, and words on the terminal.
#pragma once

#include <lapilli/json.hpp>

#include <cstdio>
#include <exception>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace excubitor::cli {

using Args = std::vector<std::string>;

inline void write_to(std::FILE* stream, std::string_view text) {
    std::fwrite(text.data(), 1, text.size(), stream);
    std::fflush(stream);
}
inline void say(const std::string& name, const std::string& line) { write_to(stdout, "[" + name + "] " + line + "\n"); }
inline void print(const lapilli::Json& value) { write_to(stdout, lapilli::json::stringify(value, 2) + "\n"); }

/** `--name <value>` */
inline std::optional<std::string> option(const Args& args, const std::string& name) {
    for (std::size_t i = 0; i + 1 < args.size(); ++i) {
        if (args[i] == "--" + name) return args[i + 1];
    }
    return std::nullopt;
}
/** `--name` */
inline bool flag(const Args& args, const std::string& name) {
    for (const auto& argument : args) {
        if (argument == "--" + name) return true;
    }
    return false;
}

/** 0, or 1 after "[name] reason" on stderr. */
inline int guarded(const std::string& name, const std::function<void()>& work) {
    try {
        work();
        return 0;
    } catch (const std::exception& error) {
        write_to(stderr, "[" + name + "] " + error.what() + "\n");
        return 1;
    }
}

} // namespace excubitor::cli
