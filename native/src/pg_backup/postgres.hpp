// Domain: pg-backup
// The few statements pg-backup sends itself: row counts, and making, renaming and dropping databases (src/pg-backup/sql.ts). They
// go through the libpq of the pinned PostgreSQL, loaded while running. An error leaves as an SQLSTATE or a word on the
// connection only, because a server's message can quote a value and libpq's the connection.
#pragma once

#include <lapilli/json.hpp>

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace excubitor::pg_backup {

struct Connection {
    int port = 0;
    std::string role;
    std::string password;
    std::string database;
};

/** A row's columns in order; nullopt for NULL. */
using Row = std::vector<std::optional<std::string>>;

class Client {
public:
    virtual ~Client() = default;
    /** Parameters are text ($1, ...). Throws std::runtime_error, safe to show. */
    virtual std::vector<Row> query(const std::string& sql, const std::vector<std::string>& parameters = {}) = 0;
};
/** Opens a connection to 127.0.0.1. Throws like a query. */
using Connect = std::function<std::unique_ptr<Client>(const Connection& connection)>;
/** With the libpq in that folder (elsewhere than on Windows, the system's). */
Connect libpq_connect(const std::string& bin_dir);

struct TableRows {
    /** schema.table */
    std::string table;
    /** nullopt: its rows were left out on purpose. */
    std::optional<long long> rows;
};
/** Every user table with its number of rows; none for the excluded ones and what inherits from them. */
std::vector<TableRows> count_tables(Client& client, const std::vector<std::string>& excluded);
/** [{table, rows}] */
lapilli::Json tables_json(const std::vector<TableRows>& tables);
std::vector<TableRows> tables_of(const lapilli::Json& list);

/** What is left of a libpq message with an SQLSTATE in it. */
std::string safe_connect_error(const std::string& message);

} // namespace excubitor::pg_backup
