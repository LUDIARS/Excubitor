// Domain: persistence
#include "db/sqlite.hpp"

#include "common/narrow.hpp"

#include <sqlite3.h>

#include <memory>

namespace excubitor::db {
namespace {

constexpr int kBusyTimeoutMs = 5000;

struct StatementDeleter {
    void operator()(sqlite3_stmt* statement) const { sqlite3_finalize(statement); }
};
using Statement = std::unique_ptr<sqlite3_stmt, StatementDeleter>;

[[noreturn]] void fail(sqlite3* handle, const std::string& what) {
    throw SqliteError(what + ": " + (handle ? sqlite3_errmsg(handle) : "out of memory"));
}

Statement prepare(sqlite3* handle, const std::string& sql, const std::vector<Value>& params) {
    sqlite3_stmt* raw = nullptr;
    if (sqlite3_prepare_v2(handle, sql.c_str(), narrow<int>(sql.size()), &raw, nullptr) != SQLITE_OK) {
        fail(handle, "prepare");
    }
    Statement statement(raw);
    for (std::size_t i = 0; i < params.size(); ++i) {
        const int index = static_cast<int>(i) + 1;
        const Value& value = params[i];
        int status = SQLITE_OK;
        if (std::holds_alternative<std::monostate>(value)) {
            status = sqlite3_bind_null(raw, index);
        } else if (const auto* integer = std::get_if<std::int64_t>(&value)) {
            status = sqlite3_bind_int64(raw, index, *integer);
        } else if (const auto* real = std::get_if<double>(&value)) {
            status = sqlite3_bind_double(raw, index, *real);
        } else {
            const std::string& text = std::get<std::string>(value);
            status = sqlite3_bind_text(raw, index, text.data(), narrow<int>(text.size()), SQLITE_TRANSIENT);
        }
        if (status != SQLITE_OK) fail(handle, "bind");
    }
    return statement;
}

Value column(sqlite3_stmt* statement, int index) {
    switch (sqlite3_column_type(statement, index)) {
    case SQLITE_INTEGER:
        return static_cast<std::int64_t>(sqlite3_column_int64(statement, index));
    case SQLITE_FLOAT:
        return sqlite3_column_double(statement, index);
    case SQLITE_NULL:
        return std::monostate{};
    default: {
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): SQLite returns UTF-8 as unsigned char* (§C2.5)
        const auto* text = reinterpret_cast<const char*>(sqlite3_column_text(statement, index));
        return std::string(text ? text : "", static_cast<std::size_t>(sqlite3_column_bytes(statement, index)));
    }
    }
}

} // namespace

std::optional<std::int64_t> as_integer(const Value& value) {
    if (const auto* integer = std::get_if<std::int64_t>(&value)) return *integer;
    if (const auto* real = std::get_if<double>(&value)) return static_cast<std::int64_t>(*real);
    return std::nullopt;
}

std::optional<std::string> as_text(const Value& value) {
    if (const auto* text = std::get_if<std::string>(&value)) return *text;
    return std::nullopt;
}

lapilli::Json to_json(const Value& value) {
    if (const auto* integer = std::get_if<std::int64_t>(&value)) return *integer;
    if (const auto* real = std::get_if<double>(&value)) return *real;
    if (const auto* text = std::get_if<std::string>(&value)) return *text;
    return nullptr;
}

Database::Database(const std::string& path, bool create)
    : Database(path, create ? Mode::create : Mode::existing) {}

Database::Database(const std::string& path, Mode mode) {
    const int flags = SQLITE_OPEN_FULLMUTEX | (mode == Mode::read_only ? SQLITE_OPEN_READONLY :
        SQLITE_OPEN_READWRITE | (mode == Mode::create ? SQLITE_OPEN_CREATE : 0));
    if (sqlite3_open_v2(path.c_str(), &handle_, flags, nullptr) != SQLITE_OK) {
        const std::string message = handle_ ? sqlite3_errmsg(handle_) : "out of memory";
        sqlite3_close(handle_);
        handle_ = nullptr;
        throw SqliteError("open " + path + ": " + message);
    }
    sqlite3_busy_timeout(handle_, kBusyTimeoutMs);
}

Database::~Database() { sqlite3_close(handle_); }

void Database::exec(const std::string& sql) {
    char* error = nullptr;
    if (sqlite3_exec(handle_, sql.c_str(), nullptr, nullptr, &error) != SQLITE_OK) {
        const std::string message = error ? error : sqlite3_errmsg(handle_);
        sqlite3_free(error);
        throw SqliteError("exec: " + message);
    }
}

bool Database::moved() const {
    int moved = 0;
    return sqlite3_file_control(handle_, "main", SQLITE_FCNTL_HAS_MOVED, &moved) == SQLITE_OK && moved != 0;
}

int Database::run(const std::string& sql, const std::vector<Value>& params) {
    Statement statement = prepare(handle_, sql, params);
    int status = SQLITE_ROW;
    while ((status = sqlite3_step(statement.get())) == SQLITE_ROW) {
    }
    if (status != SQLITE_DONE) fail(handle_, "step");
    return sqlite3_changes(handle_);
}

std::vector<Row> Database::all(const std::string& sql, const std::vector<Value>& params) {
    Statement statement = prepare(handle_, sql, params);
    std::vector<Row> rows;
    int status = SQLITE_ROW;
    while ((status = sqlite3_step(statement.get())) == SQLITE_ROW) {
        Row row;
        const int count = sqlite3_column_count(statement.get());
        for (int i = 0; i < count; ++i) row.push_back(column(statement.get(), i));
        rows.push_back(std::move(row));
    }
    if (status != SQLITE_DONE) fail(handle_, "step");
    return rows;
}

lapilli::Json Database::objects(const std::string& sql, const std::vector<Value>& params) {
    Statement statement = prepare(handle_, sql, params);
    lapilli::Json rows = lapilli::Json::array();
    int status = SQLITE_ROW;
    while ((status = sqlite3_step(statement.get())) == SQLITE_ROW) {
        lapilli::Json row = lapilli::Json::object();
        const int count = sqlite3_column_count(statement.get());
        for (int i = 0; i < count; ++i) row[sqlite3_column_name(statement.get(), i)] = to_json(column(statement.get(), i));
        rows.push_back(std::move(row));
    }
    if (status != SQLITE_DONE) fail(handle_, "step");
    return rows;
}

} // namespace excubitor::db
