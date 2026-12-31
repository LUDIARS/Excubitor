// Domain: test-environment
// Shared helpers for the stage-2 tests: a fake environment, a scratch directory that removes
// itself, and the path of the checked-in fixtures (native/tests/fixtures).
#pragma once

#include "common/env.hpp"

#include <lapilli/crypto.hpp>
#include <lapilli/fs.hpp>

#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>

#ifndef EXCUBITOR_NATIVE_FIXTURES
#define EXCUBITOR_NATIVE_FIXTURES "native/tests/fixtures"
#endif

namespace excubitor::test {

class FakeEnv final : public env::Reader {
public:
    FakeEnv() = default;
    explicit FakeEnv(std::map<std::string, std::string> values) : values_(std::move(values)) {}
    void set(const std::string& name, std::string value) { values_[name] = std::move(value); }
    [[nodiscard]] std::optional<std::string> get(std::string_view name) const override {
        const auto it = values_.find(std::string(name));
        if (it == values_.end()) return std::nullopt;
        return it->second;
    }

private:
    std::map<std::string, std::string> values_;
};

class TempDir {
public:
    TempDir() : path_(std::filesystem::temp_directory_path() / ("ex-native-test-" + lapilli::crypto::random_hex(8))) {
        std::filesystem::create_directories(path_);
    }
    ~TempDir() {
        std::error_code ec;
        std::filesystem::remove_all(path_, ec);
    }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;

    /** The directory, '/'-separated UTF-8. */
    [[nodiscard]] std::string str() const { return lapilli::fs::to_posix(path_); }
    [[nodiscard]] std::string file(std::string_view relative) const { return str() + "/" + std::string(relative); }
    void write(std::string_view relative, std::string_view text) const {
        lapilli::fs::write_file(path_ / lapilli::fs::from_utf8(relative), text, true);
    }

private:
    std::filesystem::path path_;
};

inline std::string fixture(std::string_view relative) {
    return lapilli::fs::read_file_or_throw(
        lapilli::fs::from_utf8(std::string(EXCUBITOR_NATIVE_FIXTURES) + "/" + std::string(relative)), 16u << 20);
}

} // namespace excubitor::test
