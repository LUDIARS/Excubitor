// Domain: logging
// DuckDB for the day logs that were packed into Parquet. Its C library is loaded when it is first needed,
// so the executable starts without it: <folder of the executable>, then EXCUBITOR_DUCKDB_LIBRARY, then the
// one the Node backend uses (node_modules/@duckdb/node-bindings-<platform>-<arch>). Only the part of the C
// API used here is declared, as duckdb.h of 1.x has it.
#pragma once

#include "common/env.hpp"
#include "common/shared_library.hpp"

#include <lapilli/json.hpp>

#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace excubitor::log {

class DuckDbError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

/** The loaded library. */
class DuckDbLibrary {
public:
    /** The places looked at, in order. */
    static std::vector<std::string> candidates(const env::Reader& env, const std::string& root_dir, const std::string& executable_dir);
    /** Throws DuckDbError naming every place when none can be loaded. */
    explicit DuckDbLibrary(const std::vector<std::string>& paths);
    ~DuckDbLibrary();
    DuckDbLibrary(const DuckDbLibrary&) = delete;
    DuckDbLibrary& operator=(const DuckDbLibrary&) = delete;

    [[nodiscard]] std::string version() const;

    struct Api;
    [[nodiscard]] const Api& api() const { return *api_; }

private:
    std::unique_ptr<SharedLibrary> library_;
    std::unique_ptr<Api> api_;
};

/** An in-memory database with one connection. */
class DuckDb {
public:
    using Parameter = std::pair<std::string, std::variant<double, std::string>>;

    explicit DuckDb(const DuckDbLibrary& library);
    ~DuckDb();
    DuckDb(const DuckDb&) = delete;
    DuckDb& operator=(const DuckDb&) = delete;

    /** The rows, every value as text (nullopt for NULL). Parameters are named: "$from". Throws DuckDbError. */
    std::vector<std::vector<std::optional<std::string>>> query(const std::string& sql, const std::vector<Parameter>& parameters = {});

private:
    const DuckDbLibrary::Api& api_;
    void* database_ = nullptr;
    void* connection_ = nullptr;
};

/** 'text' for SQL: a file path that was listed here, with '/' separators. */
std::string duckdb_string(const std::string& path);

} // namespace excubitor::log
