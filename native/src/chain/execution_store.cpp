// Domain: service-chain
#include "chain/execution_store.hpp"

#include <portus/chain_host.hpp>

#include <utility>

namespace excubitor::chain {
namespace {

constexpr const char* kColumns = "service, chain, call, tenant, project, kick, idem, attempt, execution, pin, digest, origin, accepted_at";
/** As long as the ledger keeps a chain. */
constexpr std::int64_t kLongestUseMs = portus::kChainMaxMs + portus::kChainIdentityMs;

/** Text of a value this class wrote. */
portus::Json json_in(const std::string& text) {
    try {
        return portus::Json::parse(text);
    } catch (const portus::JsonError&) {
        return {};
    }
}

} // namespace

ExecutionStore::ExecutionStore(db::SharedDatabase& database) : database_(database) {
    database_.with([](db::Database& db) {
        db.exec("CREATE TABLE IF NOT EXISTS service_executions (service TEXT NOT NULL, chain TEXT NOT NULL, call TEXT NOT NULL, "
                "tenant TEXT NOT NULL, project TEXT NOT NULL, kick TEXT NOT NULL, idem TEXT NOT NULL, attempt INTEGER NOT NULL, "
                "execution TEXT NOT NULL UNIQUE, pin TEXT NOT NULL, digest TEXT NOT NULL, origin TEXT NOT NULL, accepted_at INTEGER NOT NULL, "
                "PRIMARY KEY (service, chain, call), UNIQUE (service, tenant, project, kick), UNIQUE (service, tenant, project, idem, attempt))");
    });
}

std::vector<Execution> ExecutionStore::select(const std::string& where, const std::vector<db::Value>& values) {
    const auto rows = database_.with([&](db::Database& db) { return db.all(std::string("SELECT ") + kColumns + " FROM service_executions WHERE " + where, values); });
    std::vector<Execution> out;
    for (const auto& row : rows) {
        const auto text = [&row](std::size_t i) { return db::as_text(row[i]).value_or(""); };
        Execution each;
        each.key = {text(0), text(1), text(2)};
        each.tenant = text(3);
        each.project = text(4);
        each.kick = text(5);
        each.idem = text(6);
        each.attempt = static_cast<int>(db::as_integer(row[7]).value_or(1));
        each.id = text(8);
        each.pin = json_in(text(9));
        each.digest = text(10);
        each.origin = json_in(text(11));
        each.accepted_at_ms = db::as_integer(row[12]).value_or(0);
        out.push_back(std::move(each));
    }
    return out;
}

std::vector<Execution> ExecutionStore::like(const Execution& wanted) {
    return select("service = ?1 AND ((tenant = ?2 AND project = ?3 AND (kick = ?4 OR (idem = ?5 AND attempt = ?6))) OR (chain = ?7 AND call = ?8))",
                  {wanted.key.service, wanted.tenant, wanted.project, wanted.kick, wanted.idem, static_cast<std::int64_t>(wanted.attempt), wanted.key.chain, wanted.key.call});
}

std::optional<Execution> ExecutionStore::of_kick(const std::string& service, const std::string& tenant, const std::string& project, const std::string& kick) {
    auto found = select("service = ?1 AND tenant = ?2 AND project = ?3 AND kick = ?4", {service, tenant, project, kick});
    return found.empty() ? std::nullopt : std::optional(std::move(found.front()));
}

std::optional<Execution> ExecutionStore::of_chain(const portus::ChainKey& key) {
    auto found = select("service = ?1 AND chain = ?2 AND call = ?3", {key.service, key.chain, key.call});
    return found.empty() ? std::nullopt : std::optional(std::move(found.front()));
}

void ExecutionStore::insert(const Execution& execution) {
    database_.transaction([&](db::Database& db) {
        db.run("DELETE FROM service_executions WHERE accepted_at < ?1 AND NOT EXISTS (SELECT 1 FROM process_chains AS kept "
               "WHERE kept.service = service_executions.service AND kept.chain = service_executions.chain AND kept.call = service_executions.call)",
               {execution.accepted_at_ms - kLongestUseMs});
        db.run(std::string("INSERT INTO service_executions (") + kColumns + ") VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11, ?12, ?13)",
               {execution.key.service, execution.key.chain, execution.key.call, execution.tenant, execution.project, execution.kick, execution.idem,
                static_cast<std::int64_t>(execution.attempt), execution.id, execution.pin.dump(), execution.digest, execution.origin.dump(), execution.accepted_at_ms});
    });
}

void ExecutionStore::erase(const portus::ChainKey& key) {
    database_.with([&](db::Database& db) { db.run("DELETE FROM service_executions WHERE service = ?1 AND chain = ?2 AND call = ?3", {key.service, key.chain, key.call}); });
}

} // namespace excubitor::chain
