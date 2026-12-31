// Domain: logging
#include "log/duckdb.hpp"

#include "common/node_path.hpp"

#include <algorithm>
#include <cstdint>

namespace excubitor::log {
namespace {

// duckdb.h: handles are pointers to a struct with one pointer; states are 0 (success) or 1.
using Handle = void*;
using Index = std::uint64_t;
struct Result {
    Index column_count;
    Index row_count;
    Index rows_changed;
    void* columns;
    char* error_message;
    void* internal_data;
};

#ifdef _WIN32
constexpr const char* kFile = "duckdb.dll";
constexpr const char* kPackage = "@duckdb/node-bindings-win32-";
#elif defined(__APPLE__)
constexpr const char* kFile = "libduckdb.dylib";
constexpr const char* kPackage = "@duckdb/node-bindings-darwin-";
#else
constexpr const char* kFile = "libduckdb.so";
constexpr const char* kPackage = "@duckdb/node-bindings-linux-";
#endif
#if defined(__aarch64__) || defined(_M_ARM64)
constexpr const char* kArch = "arm64";
#else
constexpr const char* kArch = "x64";
#endif

} // namespace

struct DuckDbLibrary::Api {
    const char* (*library_version)();
    int (*open)(const char* path, Handle* database);
    void (*close)(Handle* database);
    int (*connect)(Handle database, Handle* connection);
    void (*disconnect)(Handle* connection);
    int (*prepare)(Handle connection, const char* sql, Handle* statement);
    const char* (*prepare_error)(Handle statement);
    int (*parameter_index)(Handle statement, Index* index, const char* name);
    int (*bind_double)(Handle statement, Index index, double value);
    int (*bind_text)(Handle statement, Index index, const char* value, Index length);
    int (*execute)(Handle statement, Result* result);
    void (*destroy_prepare)(Handle* statement);
    const char* (*result_error)(Result* result);
    Index (*column_count)(Result* result);
    Index (*row_count)(Result* result);
    bool (*is_null)(Result* result, Index column, Index row);
    char* (*text)(Result* result, Index column, Index row);
    void (*destroy_result)(Result* result);
    void (*free)(void* memory);
};

std::vector<std::string> DuckDbLibrary::candidates(const env::Reader& env, const std::string& root_dir, const std::string& executable_dir) {
    std::vector<std::string> out{node_path::join(executable_dir, kFile)};
    if (const auto given = env.get("EXCUBITOR_DUCKDB_LIBRARY"); given && !given->empty()) out.push_back(*given);
    out.push_back(node_path::join(root_dir, std::string("node_modules/") + kPackage + kArch + "/" + kFile));
    return out;
}

DuckDbLibrary::DuckDbLibrary(const std::vector<std::string>& paths) : api_(std::make_unique<Api>()) {
    std::string looked;
    for (const auto& path : paths) {
        library_ = std::make_unique<SharedLibrary>(path);
        if (library_->loaded()) break;
        library_.reset();
        looked += (looked.empty() ? "" : ", ") + path;
    }
    if (!library_) throw DuckDbError("the DuckDB library could not be loaded (" + looked + ")");
    library_->bind("duckdb_library_version", api_->library_version);
    library_->bind("duckdb_open", api_->open);
    library_->bind("duckdb_close", api_->close);
    library_->bind("duckdb_connect", api_->connect);
    library_->bind("duckdb_disconnect", api_->disconnect);
    library_->bind("duckdb_prepare", api_->prepare);
    library_->bind("duckdb_prepare_error", api_->prepare_error);
    library_->bind("duckdb_bind_parameter_index", api_->parameter_index);
    library_->bind("duckdb_bind_double", api_->bind_double);
    library_->bind("duckdb_bind_varchar_length", api_->bind_text);
    library_->bind("duckdb_execute_prepared", api_->execute);
    library_->bind("duckdb_destroy_prepare", api_->destroy_prepare);
    library_->bind("duckdb_result_error", api_->result_error);
    library_->bind("duckdb_column_count", api_->column_count);
    library_->bind("duckdb_row_count", api_->row_count);
    library_->bind("duckdb_value_is_null", api_->is_null);
    library_->bind("duckdb_value_varchar", api_->text);
    library_->bind("duckdb_destroy_result", api_->destroy_result);
    library_->bind("duckdb_free", api_->free);
}

DuckDbLibrary::~DuckDbLibrary() = default;

std::string DuckDbLibrary::version() const { return api_->library_version(); }

DuckDb::DuckDb(const DuckDbLibrary& library) : api_(library.api()) {
    if (api_.open(":memory:", &database_) != 0) throw DuckDbError("DuckDB could not be opened");
    if (api_.connect(database_, &connection_) != 0) {
        api_.close(&database_);
        throw DuckDbError("DuckDB gave no connection");
    }
}

DuckDb::~DuckDb() {
    api_.disconnect(&connection_);
    api_.close(&database_);
}

std::vector<std::vector<std::optional<std::string>>> DuckDb::query(const std::string& sql, const std::vector<Parameter>& parameters) {
    struct Statement {
        const DuckDbLibrary::Api& api;
        Handle handle = nullptr;
        ~Statement() { api.destroy_prepare(&handle); }
    } statement{api_};
    struct Rows {
        const DuckDbLibrary::Api& api;
        Result result{};
        ~Rows() { api.destroy_result(&result); }
    } rows{api_};
    const auto text_or = [](const char* text, const char* fallback) { return std::string(text != nullptr ? text : fallback); };
    if (api_.prepare(connection_, sql.c_str(), &statement.handle) != 0) {
        throw DuckDbError(text_or(api_.prepare_error(statement.handle), "DuckDB refused the statement"));
    }
    for (const auto& [name, value] : parameters) {
        Index index = 0;
        if (api_.parameter_index(statement.handle, &index, name.c_str()) != 0) throw DuckDbError("DuckDB knows no parameter $" + name);
        const auto* text = std::get_if<std::string>(&value);
        const int status = text != nullptr ? api_.bind_text(statement.handle, index, text->data(), text->size())
                                           : api_.bind_double(statement.handle, index, std::get<double>(value));
        if (status != 0) throw DuckDbError("DuckDB refused the value of $" + name);
    }
    if (api_.execute(statement.handle, &rows.result) != 0) throw DuckDbError(text_or(api_.result_error(&rows.result), "DuckDB query failed"));
    const Index columns = api_.column_count(&rows.result);
    const Index count = api_.row_count(&rows.result);
    std::vector<std::vector<std::optional<std::string>>> out;
    for (Index row = 0; row < count; ++row) {
        auto& values = out.emplace_back();
        for (Index column = 0; column < columns; ++column) {
            if (api_.is_null(&rows.result, column, row)) {
                values.emplace_back();
                continue;
            }
            char* const text = api_.text(&rows.result, column, row);
            values.emplace_back(text == nullptr ? "" : text);
            api_.free(text);
        }
    }
    return out;
}

std::string duckdb_string(const std::string& path) {
    std::string out = "'";
    for (const char c : path) {
        if (c == '\'') out += "''";
        else out += c == '\\' ? '/' : c;
    }
    return out + "'";
}

} // namespace excubitor::log
