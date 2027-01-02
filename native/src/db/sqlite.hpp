// Domain: persistence
// A small RAII wrapper over the SQLite C API: one connection, prepared statements with
// positional parameters (?1, ?2 ...), rows as variants. The Node version reaches the same file
// (data/excubitor.sqlite) through better-sqlite3, whose default busy timeout (5 s) is kept.
#pragma once

#include <cstdint>
#include <lapilli/json.hpp>

#include <optional>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

struct sqlite3;

namespace excubitor::db {

class SqliteError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

/** A bound value or a column: NULL, integer, real or text. */
using Value = std::variant<std::monostate, std::int64_t, double, std::string>;
using Row = std::vector<Value>;

/** nullopt for NULL; the integer otherwise (reals are truncated, as SQLite's own conversion). */
std::optional<std::int64_t> as_integer(const Value& value);
std::optional<std::string> as_text(const Value& value);
/** The value as JSON (NULL is null). */
lapilli::Json to_json(const Value& value);

class Database {
public:
    /** Opens (and creates when allowed) the file. Throws SqliteError. */
    explicit Database(const std::string& path, bool create = false);
    enum class Mode { read_only, existing, create };
    Database(const std::string& path, Mode mode);
    ~Database();
    Database(const Database&) = delete;
    Database& operator=(const Database&) = delete;

    /** Runs one or more statements without parameters (schema, pragmas). */
    void exec(const std::string& sql);
    /** Runs one statement; returns the number of changed rows. */
    int run(const std::string& sql, const std::vector<Value>& params = {});
    /** Runs one statement and returns every row. */
    std::vector<Row> all(const std::string& sql, const std::vector<Value>& params = {});
    /** The rows as better-sqlite3 gives them: one object a row, keyed by column name, in column order. */
    lapilli::Json objects(const std::string& sql, const std::vector<Value>& params = {});

    /** The file was renamed, replaced or deleted since it was opened. Always false where an open file cannot be (Windows). */
    [[nodiscard]] bool moved() const;

private:
    sqlite3* handle_ = nullptr;
};

} // namespace excubitor::db
