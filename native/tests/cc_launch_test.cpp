// Domain: federation
#include "support/cc_fixture.hpp"
#include "support/test_support.hpp"
#include <lapilli/test/check.hpp>
#include <future>

namespace {
using namespace excubitor;
using namespace excubitor::federation::cc_launch;

struct Lab {
    test::TempDir dir;
    db::Database db{dir.file("trial.db"),true};
    local_control::ClientOptions ipc;
    Lab() {
        db::ensure_excubitor_schema(db);
        ipc.endpoint=dir.file("absent.sock");
        ipc.timeout=std::chrono::milliseconds(100);
    }
};

LAPILLI_TEST("Cc-only: deny invalid authority, scope and proof before admission") {
    Lab l;
    test::SyntheticCc f;
    LAPILLI_CHECK(dispatch(l.db,l.ipc,{},f.r,f.credential)==Result::denied);
    LAPILLI_CHECK(dispatch(l.db,l.ipc,f.authority(),f.r,"")==Result::denied);
    LAPILLI_CHECK(dispatch(l.db,l.ipc,f.authority(),f.r,"revoked")==Result::denied);
    auto denied=[&](auto change) {
        test::SyntheticCc a;
        change(a);
        LAPILLI_CHECK(a.send(l.db,l.ipc)==Result::denied);
    };
    denied([](auto& a){a.r.https=false;});
    denied([](auto& a){a.r.path="/api/v1/operations";});
    denied([](auto& a){a.r.mode="legacy-monitor";});
    denied([](auto& a){a.r.subject=a.p.subject="fixture/other";});
    denied([](auto& a){a.r.audience=a.p.audience="fixture/elsewhere";a.sign();});
    denied([](auto& a){a.p.audience="fixture/elsewhere";});
    denied([](auto& a){a.p.registered_peer=false;});
    denied([](auto& a){a.p.covered=false;});
    denied([](auto& a){a.p.native_target_enabled=false;});
    denied([](auto& a){a.p.preflight_ok=false;});
    denied([](auto& a){a.p.action="operation:restart";});
    denied([](auto& a){a.p.resource="service:other";});
    denied([](auto& a){a.p.resource="service:*";});
    denied([](auto& a){a.p.issued_ms+=30000;});
    denied([](auto& a){a.p.expires_ms=a.r.timestamp_ms;});
    denied([](auto& a){a.p.expires_ms=a.p.issued_ms+60001;});
    denied([](auto& a){a.r.timestamp_ms-=30001;a.sign();});
    denied([](auto& a){a.r.proof.front()^=1;});
    denied([](auto& a){a.p.confirmation_key.front()^=1;});
    denied([](auto& a){a.r.body+=" ";});
    denied([](auto& a){a.r.body.pop_back();a.r.body+=R"(,"environment":"other"})";a.sign();});
    denied([](auto& a){a.r.body.pop_back();a.r.body+=R"(,"action":"restart"})";a.sign();});
    denied([](auto& a){a.r.body=R"({"target":{"kind":"excubitor"},"action":"restart"})";a.sign();});
    test::SyntheticCc stop("stop");
    LAPILLI_CHECK(stop.send(l.db,l.ipc)==Result::denied);
    for (auto verb:{"start","restart"}) {
        test::SyntheticCc redis(verb);
        redis.r.body.replace(redis.r.body.find("demo"),4,"redis-local");
        redis.p.resource="service:redis-local";
        redis.sign();
        bool called=false;
        auto permit=[&](auto,auto,auto) { called=true; return redis.p; };
        LAPILLI_CHECK(dispatch(l.db,l.ipc,permit,redis.r,redis.credential)==Result::denied);
        LAPILLI_CHECK(!called);
    }
    LAPILLI_CHECK(l.db.all("SELECT * FROM mesh_request_nonces").empty());
    LAPILLI_CHECK(l.db.all("SELECT * FROM audit_log").empty());
}

LAPILLI_TEST("Cc-only: audit transaction, concurrent replay, IPC loss and reopened ledger") {
    Lab l;
    test::SyntheticCc f("restart");
    l.db.exec("CREATE TRIGGER deny_audit BEFORE INSERT ON audit_log BEGIN SELECT RAISE(ABORT,'blocked'); END");
    LAPILLI_CHECK(f.send(l.db,l.ipc)==Result::unavailable);
    LAPILLI_CHECK(l.db.all("SELECT * FROM mesh_request_nonces").empty());
    l.db.exec("DROP TRIGGER deny_audit");
    auto run=[&] {
        db::Database owner(l.dir.file("trial.db"));
        return f.send(owner,l.ipc);
    };
    auto other=std::async(std::launch::async,run);
    const auto a=run(), b=other.get();
    LAPILLI_CHECK((a==Result::indeterminate && b==Result::replay) ||
                  (a==Result::replay && b==Result::indeterminate));
    LAPILLI_CHECK(run()==Result::replay);
    LAPILLI_CHECK(l.db.all("SELECT * FROM mesh_request_nonces").size()==1);
    auto rows=l.db.all("SELECT payload FROM audit_log WHERE actor='cc:fixture/cc' AND target_id='demo'");
    LAPILLI_CHECK(rows.size()==4);
    for (const auto& row:rows) {
        auto payload=std::get<std::string>(row[0]);
        LAPILLI_CHECK(!payload.contains(f.credential) && !payload.contains(f.r.nonce));
    }
}
}
