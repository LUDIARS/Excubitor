// Domain: service-chain
#include "chain/ledger_lock.hpp"

namespace excubitor::chain {

bool LedgerLock::take() {
    if (held()) return true;
    held_.reset();
    try {
        auto file = std::make_unique<db::Database>(path_, true);
        // Nothing is ever written: no journal is needed beside it.
        file->exec("PRAGMA busy_timeout = 0; PRAGMA journal_mode = MEMORY; BEGIN EXCLUSIVE");
        held_ = std::move(file);
        return true;
    } catch (const db::SqliteError& error) {
        problem_ = error.what();
        return false;
    }
}

} // namespace excubitor::chain
