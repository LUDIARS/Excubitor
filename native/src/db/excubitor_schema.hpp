// Domain: persistence
// Every table the Node backend creates in data/excubitor.sqlite: applyMigrations (src/db/schema.ts,
// with src/aws-compute/schema.ts and the daily update's tables) and the colab site runner's journal
// (src/colab/journal.ts). The statements are Node's, verbatim, so a database either side created is
// the same (native/tests/parity/schema-parity.mjs). The supervisor and excubitor-backend.exe both
// apply it; each statement is idempotent.
#pragma once
#include "db/sqlite.hpp"

namespace excubitor::db {

/**
 * journal_mode = WAL, foreign_keys = ON, then every table, index and added column inside
 * BEGIN IMMEDIATE (the write lock first, so a writer on the other side makes it wait for the busy
 * timeout instead of failing the read-to-write upgrade). Throws SqliteError.
 */
void ensure_excubitor_schema(Database& database);

} // namespace excubitor::db
