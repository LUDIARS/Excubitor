// Domain: service-chain
// @spec サービスの作業チェーン / 記録の持ち主
// Which process owns the chains in the ledger (AIFormat protocol/stateful-process-chain.md, one process a store). An
// exclusive transaction on a small SQLite file of its own: SQLite's locks go with the process that holds them, also when it
// crashes, and they are the same on every platform. The database of the ledger itself stays open to every reader.
#pragma once

#include "db/sqlite.hpp"

#include <memory>
#include <string>

namespace excubitor::chain {

/** Thread-safety: none; ServiceChains calls it from one thread at a time. */
class LedgerLock {
public:
    /** Opens nothing yet. ":memory:" is a lock no other can hold. */
    explicit LedgerLock(std::string path) : path_(std::move(path)) {}

    /** Never waits. False: another process has it, or the file cannot be used (`problem`). */
    [[nodiscard]] bool take();
    /** Taken, and the file is still the one others would ask for. */
    [[nodiscard]] bool held() const { return held_ && !held_->moved(); }
    void release() { held_.reset(); }
    /** Why the last take() failed. */
    [[nodiscard]] const std::string& problem() const { return problem_; }

private:
    const std::string path_;
    std::unique_ptr<db::Database> held_;
    std::string problem_;
};

} // namespace excubitor::chain
