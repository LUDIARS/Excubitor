// Domain: http-api
// Stage 5a-2: excubitor-backend.exe's catalog watch. A change fires once after the debounce, a
// further change restarts it, new and removed files are seen at the next discovery, a failed
// discovery keeps the known files, and file_signature follows a real file.
#include "lapilli/test/check.hpp"

#include "backend/catalog_watch.hpp"
#include "support/test_support.hpp"

#include <lapilli/fs.hpp>

#include <chrono>
#include <filesystem>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

namespace be = excubitor::backend;
using namespace std::chrono_literals;
using Clock = be::CatalogWatch::Clock;

namespace {

struct Fake {
    std::vector<std::string> files{"a", "b"};
    std::map<std::string, std::string> content{{"a", "1"}, {"b", "1"}};
    bool discovery_fails = false;
    int changes = 0;
    int discoveries = 0;
    std::vector<std::string> warnings;

    be::CatalogWatchDeps deps() {
        be::CatalogWatchDeps out;
        out.discover = [this] {
            ++discoveries;
            if (discovery_fails) throw std::runtime_error("root unreadable");
            return files;
        };
        out.signature = [this](const std::string& path) {
            const auto found = content.find(path);
            return found == content.end() ? std::string("missing") : found->second;
        };
        out.on_change = [this] { ++changes; };
        out.log = [this](int, const std::string& message, const std::string&) { warnings.push_back(message); };
        return out;
    }
};

} // namespace

LAPILLI_TEST("catalog watch: a change fires once after the debounce; a further change restarts it") {
    Fake fake;
    be::CatalogWatch watch(fake.deps());
    const auto t0 = Clock::now();
    watch.prime(t0);
    LAPILLI_CHECK(!watch.step(t0 + 2s));
    LAPILLI_CHECK_EQ(fake.changes, 0);

    fake.content["a"] = "2";
    LAPILLI_CHECK(!watch.step(t0 + 4s));
    LAPILLI_CHECK(watch.next_wait() == 500ms);
    fake.content["a"] = "3";
    LAPILLI_CHECK(!watch.step(t0 + 4s + 300ms));
    LAPILLI_CHECK(!watch.step(t0 + 4s + 600ms));
    LAPILLI_CHECK(watch.step(t0 + 4s + 900ms));
    LAPILLI_CHECK_EQ(fake.changes, 1);
    LAPILLI_CHECK(!watch.step(t0 + 6s));
    LAPILLI_CHECK_EQ(fake.changes, 1);
    LAPILLI_CHECK(watch.next_wait() == 2000ms);
}

LAPILLI_TEST("catalog watch: added and removed files are seen at the next discovery") {
    Fake fake;
    be::CatalogWatch watch(fake.deps());
    const auto t0 = Clock::now();
    watch.prime(t0);
    fake.files.push_back("c");
    fake.content["c"] = "1";
    LAPILLI_CHECK(!watch.step(t0 + 2s));  // not discovered yet
    LAPILLI_CHECK(!watch.step(t0 + 15s));
    LAPILLI_CHECK(watch.step(t0 + 16s));
    fake.files = {"a"};
    LAPILLI_CHECK(!watch.step(t0 + 30s));
    LAPILLI_CHECK(watch.step(t0 + 31s));
    LAPILLI_CHECK_EQ(fake.changes, 2);
}

LAPILLI_TEST("catalog watch: a failed discovery keeps watching the known files") {
    Fake fake;
    be::CatalogWatch watch(fake.deps());
    const auto t0 = Clock::now();
    watch.prime(t0);
    fake.discovery_fails = true;
    LAPILLI_CHECK(!watch.step(t0 + 15s));
    LAPILLI_CHECK_EQ(fake.warnings.size(), std::size_t{1});
    fake.content["b"] = "2";
    LAPILLI_CHECK(!watch.step(t0 + 17s));
    LAPILLI_CHECK(watch.step(t0 + 18s));
    LAPILLI_CHECK_EQ(fake.changes, 1);
}

LAPILLI_TEST("catalog watch: a throwing handler is logged and the watch goes on") {
    Fake fake;
    auto deps = fake.deps();
    deps.on_change = [] { throw std::runtime_error("reload failed"); };
    be::CatalogWatch watch(deps);
    const auto t0 = Clock::now();
    watch.prime(t0);
    fake.content["a"] = "2";
    watch.step(t0 + 2s);
    LAPILLI_CHECK(watch.step(t0 + 3s));
    LAPILLI_CHECK_EQ(fake.warnings.size(), std::size_t{1});
}

LAPILLI_TEST("file_signature: missing, then size and time, then a rewrite with another size") {
    excubitor::test::TempDir root;
    const std::string path = root.file("x/excubitor.catalog.yaml");
    LAPILLI_CHECK_EQ(be::file_signature(path), std::string("missing"));
    root.write("x/excubitor.catalog.yaml", "services: []\n");
    const auto first = be::file_signature(path);
    LAPILLI_CHECK(first.rfind("13:", 0) == 0);
    root.write("x/excubitor.catalog.yaml", "services: [] \n");
    LAPILLI_CHECK(be::file_signature(path) != first);
}

LAPILLI_TEST("catalog watch: start primes, and stop returns at once") {
    Fake fake;
    be::CatalogWatch watch(fake.deps());
    watch.start();
    const auto started = Clock::now();
    watch.stop();
    LAPILLI_CHECK_EQ(fake.discoveries, 1);
    LAPILLI_CHECK(Clock::now() - started < 2s);
}
