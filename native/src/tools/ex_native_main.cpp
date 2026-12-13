// ex-native: the stage-0 placeholder for the shared C++ parts (stage 2 adds `dump catalog` and
// `dump env <code>`). `ex-native version` proves that OpenSSL, SQLite and yaml-cpp are linked
// and working by using each of them once.
#include "lapilli/json.hpp"

#include <openssl/crypto.h>
#include <sqlite3.h>
#include <yaml-cpp/yaml.h>

#include <cstdio>
#include <string>
#include <string_view>

namespace {

std::string sqlite_probe() {
    sqlite3* db = nullptr;
    if (sqlite3_open_v2(":memory:", &db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_MEMORY, nullptr) != SQLITE_OK) {
        sqlite3_close(db);
        return "open failed";
    }
    sqlite3_stmt* statement = nullptr;
    std::string value = "query failed";
    if (sqlite3_prepare_v2(db, "select sqlite_version()", -1, &statement, nullptr) == SQLITE_OK &&
        sqlite3_step(statement) == SQLITE_ROW) {
        value = reinterpret_cast<const char*>(sqlite3_column_text(statement, 0));
    }
    sqlite3_finalize(statement);
    sqlite3_close(db);
    return value;
}

std::string yaml_probe() {
    const YAML::Node node = YAML::Load("probe: {ok: true}");
    return node["probe"]["ok"].as<bool>() ? "ok" : "unexpected";
}

int usage() {
    std::fputs("Usage: ex-native version\n", stderr);
    return 2;
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 2 || std::string_view(argv[1]) != "version") return usage();
    lapilli::Json report = lapilli::Json::object();
    report["ex_native"] = "0.1.0";
    report["openssl"] = OpenSSL_version(OPENSSL_VERSION);
    report["sqlite"] = sqlite_probe();
    report["yaml_cpp"] = yaml_probe();
    const std::string line = lapilli::json::stringify(report) + "\n";
    std::fwrite(line.data(), 1, line.size(), stdout);
    return 0;
}
