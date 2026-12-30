// Domain: service-chain
// @spec サービスの作業チェーン / 台帳
// The saved side of the chains this service was asked for (AIFormat protocol/stateful-process-chain.md, `durable`): one row a
// chain, written before its answer goes out, so that the same request is never done twice, also after a restart.
// The table is this module's own: Node has none, and db/excubitor_schema holds only what both sides create.
#pragma once

#include "db/shared_database.hpp"

#include <portus/chain_host.hpp>

#include <cstdint>
#include <optional>
#include <vector>

namespace excubitor::chain {

/** Safe for several threads. */
class ChainLedger {
public:
    /** Creates the table when it is missing. Throws SqliteError. */
    explicit ChainLedger(db::SharedDatabase& database);

    struct Loaded {
        std::vector<portus::ChainRecord> records;
        /** Rows no one can read any more: their request may have been done, so it must not be taken again. */
        std::vector<portus::ChainKey> unreadable;
    };
    /** Every row. An unreadable one goes once nothing can ask for it any more (deadline and identity, 48 hours). Throws SqliteError. */
    Loaded load(std::int64_t now_ms);
    /** Throws SqliteError. */
    void save(const portus::ChainRecord& record, std::int64_t now_ms);
    /** The chain as it was saved last. Nullopt: it is not there, or no one can read it. Throws SqliteError. */
    std::optional<portus::ChainRecord> find(const portus::ChainKey& key);
    /** Throws SqliteError. */
    void forget(const portus::ChainKey& key);

private:
    db::SharedDatabase& database_;
};

} // namespace excubitor::chain
