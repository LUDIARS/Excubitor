// Domain: service-chain
// @spec サービスの作業チェーン / Concordia からの実行
// Which Execute a chain came from: `kick` and `idem` belong to the caller, the chain's row does not have them. One row beside
// each row of the ledger, written before the chain is taken, so that no request is taken under a second chain.
#pragma once

#include "chain/service_contract.hpp"
#include "db/shared_database.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace excubitor::chain {

/** Safe for several threads. Everything here throws SqliteError. */
class ExecutionStore {
public:
    /** Creates the table when it is missing. */
    explicit ExecutionStore(db::SharedDatabase& database);

    /** Every row that has the kick, the idem and attempt, or the chain and call of `wanted`: none, the same request, or a conflict. */
    std::vector<Execution> like(const Execution& wanted);
    std::optional<Execution> of_kick(const std::string& service, const std::string& tenant, const std::string& project, const std::string& kick);
    std::optional<Execution> of_chain(const portus::ChainKey& key);
    /** Drops the rows whose chain the ledger forgot as well. */
    void insert(const Execution& execution);
    void erase(const portus::ChainKey& key);

private:
    std::vector<Execution> select(const std::string& where, const std::vector<db::Value>& values);
    db::SharedDatabase& database_;
};

} // namespace excubitor::chain
