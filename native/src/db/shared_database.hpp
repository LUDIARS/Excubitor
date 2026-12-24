// Domain: persistence
// @spec Excubitor の C++ 移行 (native/) / 段4以降の分け方
// One connection used by several threads of excubitor-backend.exe: every use holds the lock, so a
// transaction never mixes with another thread's statements.
#pragma once

#include "db/sqlite.hpp"

#include <mutex>
#include <string>
#include <utility>

namespace excubitor::db {

/** Thread-safety: thread-safe (one caller at a time). Reentrancy: `work` runs with the lock held and must not call with() or transaction() of the same object. */
class SharedDatabase {
public:
    explicit SharedDatabase(const std::string& path, bool create = false) : database_(path, create) {}

    /** work(Database&) with the lock held. */
    template <typename Work>
    auto with(Work&& work) {
        std::lock_guard lock(mutex_);
        return std::forward<Work>(work)(database_);
    }

    /** work(Database&) in one BEGIN IMMEDIATE transaction; rolled back when it throws. */
    template <typename Work>
    void transaction(Work&& work) {
        std::lock_guard lock(mutex_);
        database_.exec("BEGIN IMMEDIATE");
        try {
            std::forward<Work>(work)(database_);
            database_.exec("COMMIT");
        } catch (...) {
            try {
                database_.exec("ROLLBACK");
            } catch (const SqliteError&) {
                // The failed statement already ended the transaction.
            }
            throw;
        }
    }

private:
    std::mutex mutex_;
    Database database_;
};

} // namespace excubitor::db
