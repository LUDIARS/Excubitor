// Domain: service-chain
#include "chain/ledger.hpp"

#include <portus/json.hpp>

#include <optional>
#include <string>
#include <utility>

namespace excubitor::chain {
namespace {

/** A chain ends within 24 hours of its start, and its identity is kept for 24 hours more. */
constexpr std::int64_t kLongestUseMs = portus::kChainMaxMs + portus::kChainIdentityMs;

std::optional<portus::ChainRecord> record_in(const std::string& text) {
    try {
        return portus::parse_chain_record(portus::Json::parse(text)).value;
    } catch (const portus::JsonError&) {
        return std::nullopt;
    }
}

} // namespace

ChainLedger::ChainLedger(db::SharedDatabase& database) : database_(database) {
    database_.with([](db::Database& db) {
        db.exec("CREATE TABLE IF NOT EXISTS process_chains (service TEXT NOT NULL, chain TEXT NOT NULL, call TEXT NOT NULL, "
                "saved_at INTEGER NOT NULL, record TEXT NOT NULL, PRIMARY KEY (service, chain, call))");
    });
}

ChainLedger::Loaded ChainLedger::load(std::int64_t now_ms) {
    const auto rows = database_.with([](db::Database& db) {
        return db.all("SELECT service, chain, call, saved_at, record FROM process_chains ORDER BY saved_at ASC, rowid ASC");
    });
    Loaded out;
    for (const auto& row : rows) {
        const portus::ChainKey key{db::as_text(row[0]).value_or(""), db::as_text(row[1]).value_or(""), db::as_text(row[2]).value_or("")};
        auto record = record_in(db::as_text(row[4]).value_or(""));
        if (record && record->key == key) {
            out.records.push_back(std::move(*record));
        } else if (db::as_integer(row[3]).value_or(0) + kLongestUseMs <= now_ms) {
            forget(key);
        } else {
            out.unreadable.push_back(key);
        }
    }
    return out;
}

void ChainLedger::save(const portus::ChainRecord& record, std::int64_t now_ms) {
    const std::string text = portus::to_json(record).dump();
    database_.with([&](db::Database& db) {
        db.run("INSERT INTO process_chains (service, chain, call, saved_at, record) VALUES (?1, ?2, ?3, ?4, ?5) "
               "ON CONFLICT (service, chain, call) DO UPDATE SET saved_at = excluded.saved_at, record = excluded.record",
               {record.key.service, record.key.chain, record.key.call, now_ms, text});
    });
}

void ChainLedger::forget(const portus::ChainKey& key) {
    database_.with([&](db::Database& db) {
        db.run("DELETE FROM process_chains WHERE service = ?1 AND chain = ?2 AND call = ?3", {key.service, key.chain, key.call});
    });
}

} // namespace excubitor::chain
