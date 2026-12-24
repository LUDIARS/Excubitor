// Domain: pg-backup
#include "pg_backup/postgres.hpp"

#include "common/json_fields.hpp"
#include "common/narrow.hpp"
#include "common/node_path.hpp"
#include "common/number_text.hpp"
#include "common/shared_library.hpp"
#include "pg_backup/policy.hpp"

#include <array>
#include <mutex>
#include <regex>
#include <stdexcept>

namespace excubitor::pg_backup {
namespace {

#ifdef _WIN32
constexpr const char* kFile = "libpq.dll";
#elif defined(__APPLE__)
constexpr const char* kFile = "libpq.5.dylib";
#else
constexpr const char* kFile = "libpq.so.5";
#endif

/** libpq-fe.h, as much of it as is needed. */
struct Libpq {
    using Conn = void*;
    using Result = void*;
    static constexpr int kConnectionOk = 0;
    static constexpr int kCommandOk = 1;
    static constexpr int kTuplesOk = 2;
    static constexpr int kErrorsVerbose = 2;
    static constexpr int kSqlstate = 'C';

    explicit Libpq(const std::string& path) : library(path) {
        if (!library.loaded()) return;
        library.bind("PQconnectdbParams", connect);
        library.bind("PQstatus", status);
        library.bind("PQreset", reset);
        library.bind("PQfinish", finish);
        library.bind("PQerrorMessage", error_message);
        library.bind("PQsetErrorVerbosity", set_verbosity);
        library.bind("PQsetNoticeProcessor", set_notice);
        library.bind("PQexec", exec);
        library.bind("PQexecParams", exec_params);
        library.bind("PQresultStatus", result_status);
        library.bind("PQresultErrorField", error_field);
        library.bind("PQntuples", rows);
        library.bind("PQnfields", columns);
        library.bind("PQgetisnull", is_null);
        library.bind("PQgetvalue", value);
        library.bind("PQgetlength", length);
        library.bind("PQclear", clear);
    }

    SharedLibrary library;
    Conn (*connect)(const char* const* names, const char* const* values, int expand) = nullptr;
    int (*status)(Conn) = nullptr;
    void (*reset)(Conn) = nullptr;
    void (*finish)(Conn) = nullptr;
    char* (*error_message)(Conn) = nullptr;
    int (*set_verbosity)(Conn, int) = nullptr;
    void* (*set_notice)(Conn, void (*)(void*, const char*), void*) = nullptr;
    Result (*exec)(Conn, const char*) = nullptr;
    Result (*exec_params)(Conn, const char*, int, const unsigned int*, const char* const*, const int*, const int*, int) = nullptr;
    int (*result_status)(Result) = nullptr;
    char* (*error_field)(Result, int) = nullptr;
    int (*rows)(Result) = nullptr;
    int (*columns)(Result) = nullptr;
    int (*is_null)(Result, int, int) = nullptr;
    char* (*value)(Result, int, int) = nullptr;
    int (*length)(Result, int, int) = nullptr;
    void (*clear)(Result) = nullptr;
};

std::string state_error(const std::string& state) { return state == "28P01" ? "password authentication failed" : "SQLSTATE " + state; }

class PqClient final : public Client {
public:
    PqClient(std::shared_ptr<const Libpq> pq, const Connection& to) : pq_(std::move(pq)) {
        const std::string port = std::to_string(to.port);
        const std::array<const char*, 11> names{"host", "port", "user", "password", "dbname", "application_name", "connect_timeout", "client_encoding", "sslmode", "gssencmode", nullptr};
        const std::array<const char*, 11> values{"127.0.0.1", port.c_str(), to.role.c_str(), to.password.c_str(), to.database.c_str(), "ludiars-pg-backup", "10", "UTF8", "disable", "disable", nullptr};
        connection_ = pq_->connect(names.data(), values.data(), 0);
        if (connection_ != nullptr && pq_->status(connection_) != Libpq::kConnectionOk && std::string(pq_->error_message(connection_)).find("FATAL") != std::string::npos) {
            // The server refused: libpq tells its SQLSTATE only when asked to before it connects.
            (void)pq_->set_verbosity(connection_, Libpq::kErrorsVerbose);
            pq_->reset(connection_);
        }
        if (connection_ == nullptr || pq_->status(connection_) != Libpq::kConnectionOk) {
            const std::string message = connection_ == nullptr ? "" : pq_->error_message(connection_);
            if (connection_ != nullptr) pq_->finish(connection_);
            throw std::runtime_error(safe_connect_error(message));
        }
        (void)pq_->set_notice(connection_, [](void*, const char*) {}, nullptr);
    }
    ~PqClient() override { pq_->finish(connection_); }
    PqClient(const PqClient&) = delete;
    PqClient& operator=(const PqClient&) = delete;

    std::vector<Row> query(const std::string& sql, const std::vector<std::string>& parameters) override {
        std::vector<const char*> values;
        for (const auto& text : parameters) values.push_back(text.c_str());
        // CREATE and DROP DATABASE and the like go as they are, one at a time.
        const Libpq::Result raw = parameters.empty() ? pq_->exec(connection_, sql.c_str())
                                                     : pq_->exec_params(connection_, sql.c_str(), narrow<int>(values.size()), nullptr, values.data(), nullptr, nullptr, 0);
        const std::unique_ptr<void, void (*)(Libpq::Result)> result(raw, pq_->clear);
        const int status = raw == nullptr ? -1 : pq_->result_status(raw);
        if (status != Libpq::kCommandOk && status != Libpq::kTuplesOk) {
            const char* state = raw == nullptr ? nullptr : pq_->error_field(raw, Libpq::kSqlstate);
            if (state != nullptr) throw std::runtime_error(state_error(state));
            throw std::runtime_error(pq_->status(connection_) == Libpq::kConnectionOk ? "database operation failed" : "could not connect");
        }
        std::vector<Row> rows(static_cast<std::size_t>(pq_->rows(raw)));
        for (int row = 0; row < pq_->rows(raw); ++row) {
            for (int column = 0; column < pq_->columns(raw); ++column) {
                auto& cell = rows[static_cast<std::size_t>(row)].emplace_back();
                if (pq_->is_null(raw, row, column) == 0) cell = std::string(pq_->value(raw, row, column), static_cast<std::size_t>(pq_->length(raw, row, column)));
            }
        }
        return rows;
    }

private:
    std::shared_ptr<const Libpq> pq_;
    Libpq::Conn connection_ = nullptr;
};

/** User tables, each with whether it or something it inherits from is excluded. */
constexpr const char* kTablesSql = R"(
WITH RECURSIVE ancestors(relid, ancestor) AS (
  SELECT inhrelid, inhparent FROM pg_inherits
  UNION
  SELECT a.relid, i.inhparent FROM ancestors a JOIN pg_inherits i ON i.inhrelid = a.ancestor
)
SELECT n.nspname AS schema, c.relname AS name,
  (c.relname = ANY($1::text[]) OR EXISTS (
    SELECT 1 FROM ancestors a JOIN pg_class p ON p.oid = a.ancestor WHERE a.relid = c.oid AND p.relname = ANY($1::text[])
  )) AS excluded
FROM pg_class c JOIN pg_namespace n ON n.oid = c.relnamespace
WHERE c.relkind IN ('r', 'p')
  AND n.nspname NOT IN ('pg_catalog', 'information_schema')
  AND n.nspname NOT LIKE 'pg\_toast%' AND n.nspname NOT LIKE 'pg\_temp%'
ORDER BY 1, 2)";

} // namespace

std::string safe_connect_error(const std::string& message) {
    static const std::regex kState(R"((?:FATAL|ERROR):\s+([0-9A-Z]{5})\b)");
    std::smatch found;
    return std::regex_search(message, found, kState) ? state_error(found[1]) : "could not connect";
}

Connect libpq_connect(const std::string& bin_dir) {
    /** Loaded at the first connection and kept. */
    struct Loaded {
        std::mutex mutex;
        std::shared_ptr<const Libpq> pq;
    };
    return [bin_dir, held = std::make_shared<Loaded>()](const Connection& connection) -> std::unique_ptr<Client> {
        std::shared_ptr<const Libpq> pq;
        {
            std::lock_guard lock(held->mutex);
            if (!held->pq) {
                auto loaded = std::make_shared<const Libpq>(node_path::join(bin_dir, kFile));
#ifndef _WIN32
                if (!loaded->library.loaded()) loaded = std::make_shared<const Libpq>(kFile);
#endif
                if (!loaded->library.loaded()) throw std::runtime_error("PostgreSQL is not installed; run `npm run local-postgres -- install` first");
                held->pq = std::move(loaded);
            }
            pq = held->pq;
        }
        return std::make_unique<PqClient>(std::move(pq), connection);
    };
}

std::vector<TableRows> count_tables(Client& client, const std::vector<std::string>& excluded) {
    std::string names;
    for (const auto& name : excluded) names += (names.empty() ? "" : ",") + name;
    std::vector<TableRows> counts;
    for (const Row& table : client.query(kTablesSql, {"{" + names + "}"})) {
        const std::string schema = table.at(0).value_or("");
        const std::string name = table.at(1).value_or("");
        TableRows count{schema + "." + name, std::nullopt};
        if (table.at(2) != "t") {
            const auto rows = client.query("SELECT count(*)::text AS count FROM ONLY " + quote_qualified(schema, name));
            count.rows = require_integer<long long>(rows.at(0).at(0).value_or("0"));
        }
        counts.push_back(std::move(count));
    }
    return counts;
}

lapilli::Json tables_json(const std::vector<TableRows>& tables) {
    lapilli::Json list = lapilli::Json::array();
    for (const auto& table : tables) {
        lapilli::Json item = lapilli::Json::object();
        item["table"] = table.table;
        item["rows"] = fields::or_null(table.rows);
        list.push_back(std::move(item));
    }
    return list;
}

std::vector<TableRows> tables_of(const lapilli::Json& list) {
    std::vector<TableRows> tables;
    for (const auto& item : list) {
        const auto rows = fields::number(item, "rows");
        tables.push_back({fields::text_or_empty(item, "table"), rows ? std::optional(static_cast<long long>(*rows)) : std::nullopt});
    }
    return tables;
}

} // namespace excubitor::pg_backup
