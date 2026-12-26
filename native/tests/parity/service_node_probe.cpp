// Domain: service-chain
// The entrance for other services on its own, so that Concordia's side can be tried against the real one (joint test of
// spec/interface/service-execute.md). It makes keys for the test in the folder it is given and starts no service: the
// supervisor behind it only says what a real one would. Cernere is one of the test's as well, so that both sides get their
// register and credentials as they will. Ends when its stdin does.
//
//   excubitor-service-probe <folder>
//
// `alpha` takes about three seconds, `quick` none, the build of `broken` fails, `off` is disabled. The folder keeps the keys and
// the database, so that a second run is a restart.
#include "chain/capabilities.hpp"
#include "db/excubitor_schema.hpp"
#include "support/fake_authority.hpp"
#include "support/service_entrance.hpp"

#include <lapilli/fs.hpp>

#include <cstdio>
#include <filesystem>
#include <thread>

using namespace excubitor;
using lapilli::Json;

namespace {

/** The key of `name`, made on the first run. */
celeritas::Identity identity_in(const std::filesystem::path& folder, const std::string& name) {
    const auto file = folder / (name + ".key.pem");
    if (std::filesystem::exists(file)) return test::identity_of_key(lapilli::fs::read_file(file, 1 << 16).bytes);
    auto made = test::throwaway_identity();
    lapilli::fs::write_file(file, made.private_key_pem, true);
    return made;
}

std::string key_of(const celeritas::Identity& identity) { return celeritas::public_key_sha256(identity.certificate_pem).value(); }

Json unit(const char* name, const char* status, const char* effect = nullptr) {
    Json out{{"name", name}, {"status", status}};
    if (effect != nullptr) out["effect"] = effect;
    return out;
}

Json supervisor(const local_control::UnitRequest& request, const std::function<void(const Json&)>& units, const local_control::ClientOptions& options) {
    const bool stop = request.action == "stop";
    const auto step = [&](const Json& changed) {
        units(changed);
        if (request.code == "alpha") std::this_thread::sleep_for(std::chrono::milliseconds(700));
        if (!options.keep_waiting()) throw std::runtime_error("timed out");
    };
    Json value{{"code", request.code}, {"action", request.action}, {"changed", true}, {"running", !stop}, {"pid", stop ? Json(nullptr) : Json(4120)}, {"git_hash", "1cab84038a6d"}, {"health", stop ? Json(nullptr) : Json("ok")}, {"units", Json::array()}};
    step(Json::array({unit("check", "succeeded", "none"), unit(stop ? "stop-process" : "build", "running")}));
    if (request.code == "broken" && !stop) {
        Json failed = unit("build", "failed", "partial");
        failed["error"] = Json{{"kind", "build-failed"}, {"retryable", false}};
        value["changed"] = false;
        value["units"] = Json::array({failed, unit("spawn", "skipped"), unit("health-check", "skipped")});
        return Json{{"state", "failed"}, {"error", Json{{"code", "BUILD_FAILED"}, {"message", ""}}}, {"payload", Json{{"kind", "service-operation"}, {"value", value}}}};
    }
    if (stop) {
        value["units"] = Json::array({unit("stop-process", "succeeded", "committed")});
    } else {
        step(Json::array({unit("build", "succeeded", "committed"), unit("spawn", "running")}));
        step(Json::array({unit("spawn", "succeeded", "committed"), unit("health-check", "running")}));
        value["units"] = Json::array({unit("health-check", "succeeded", "none")});
    }
    return Json{{"state", "completed"}, {"payload", Json{{"kind", "service-operation"}, {"value", value}}}};
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::fputs("excubitor-service-probe <folder>\n", stderr);
        return 2;
    }
    try {
        const auto folder = std::filesystem::absolute(lapilli::fs::from_utf8(argv[1]));
        std::filesystem::create_directories(folder);
        const std::string path = lapilli::fs::to_utf8(folder / "excubitor.sqlite");
        {
            db::Database create(path, true);
            db::ensure_excubitor_schema(create);
        }
        db::SharedDatabase database(path);
        const auto own = identity_in(folder, "excubitor");
        const auto authority = identity_in(folder, "cernere");
        // Their own for each folder: never the name of a service that runs here.
        const std::string run = key_of(own).substr(0, 12);
        const chain::ServiceNodeNames names{.own = "ex-probe-" + run, .authority = "cr-probe-" + run};
        const test::FakeAuthority cernere(authority, names.authority,
                                          {{"excubitor", {.key = key_of(own), .may_call = {}, .scopes = {}}},
                                           {"concordia", {.key = key_of(identity_in(folder, "concordia")), .may_call = {"excubitor"}, .scopes = {"service:control"}}}});
        test::EntranceOptions options;
        options.link = {.private_key = own.private_key_pem, .authority_keys = {cernere.key()}, .authority_url = {},
                        .client_id = test::FakeAuthority::client_id("excubitor"), .client_secret = test::FakeAuthority::client_secret("excubitor")};
        options.names = names;
        options.lock_path = lapilli::fs::to_utf8(folder / "chains.lock");
        options.services = R"({"services":[{"code":"alpha"},{"code":"quick"},{"code":"broken"},{"code":"off","disabled":true},{"code":"excubitor"}]})";
        options.request = supervisor;
        const test::ServiceEntrance entrance(database, std::move(options));
        while (entrance.revision() != cernere.revision()) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        const Json ready{{"excubitor", Json{{"localName", names.own}, {"keySha256", key_of(own)}, {"declRev", chain::capabilities_revision()}}},
                         {"cernere", Json{{"localName", names.authority}, {"keySha256", cernere.key()}}},
                         {"concordia", Json{{"clientId", test::FakeAuthority::client_id("concordia")}, {"clientSecret", test::FakeAuthority::client_secret("concordia")}}}};
        std::printf("%s\n", lapilli::json::stringify(ready).c_str());
        std::fflush(stdout);
        while (std::getchar() != EOF) {}
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "excubitor-service-probe: %s\n", error.what());
        return 1;
    }
}
