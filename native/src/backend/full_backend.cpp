// Domain: http-api
#include "backend/full_backend.hpp"

#include "backend/build_version.hpp"
#include "common/node_path.hpp"
#include "common/static_files.hpp"
#include "local_control/client.hpp"

#include <charconv>
#include <chrono>
#include <utility>

namespace excubitor::backend {

using lapilli::Json;

namespace {

long long epoch_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

ApiRouterOptions router_options(const FullBackendOptions& options) {
    ApiRouterOptions out;
    // No allowlist and no Access verifier: only this machine's own browser and programs reach these routes.
    out.log = [log = options.log](int level, const std::string& message, const Json& fields) { log("excubitor.http", level, message, fields); };
    out.new_id = [] { return local_control::random_uuid(); };
    out.now_ms = epoch_ms;
    out.slow_ms = positive_env(*options.env, "EXCUBITOR_SLOW_REQUEST_MS", 5000);
    return out;
}

} // namespace

long long positive_env(const env::Reader& env, const char* name, long long fallback) {
    const std::string text = env.get(name).value_or("");
    long long value = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    return error == std::errc{} && end == text.data() + text.size() && value > 0 ? value : fallback;
}

FullBackend::FullBackend(FullBackendOptions options)
    : options_(std::move(options)), pages_(node_path::join(options_.root, "frontend/dist")), router_(router_options(options_)) {
    add_system_routes(router_, options_.boot, versions_, catalog_, *options_.env);
}

FullBackend::~FullBackend() { stop(); }

void FullBackend::use_catalog(Json catalog) { catalog_.set(std::move(catalog)); }

void FullBackend::start() {
    version_thread_ = std::thread([this] { watch_version(); });
}

void FullBackend::stop() {
    {
        std::lock_guard lock(mutex_);
        stopping_ = true;
    }
    wake_.notify_all();
    if (version_thread_.joinable()) version_thread_.join();
}

std::optional<LocalResponse> FullBackend::answer(const HttpRequest& request) const {
    auto answer = router_.handle(request);
    if (answer || (request.method != "GET" && request.method != "HEAD")) return answer;
    auto file = read_static_file(pages_, request.path);
    if (!file) return std::nullopt;
    LocalResponse page;
    page.content_type = std::move(file->content_type);
    page.body = std::move(file->body);
    // The page is a program of its own: the policy of the plain pages (no scripts) would leave it blank.
    page.headers = {{"Cache-Control", "no-cache"}, {"Content-Security-Policy", "object-src 'none'; base-uri 'self'"}};
    return page;
}

bool FullBackend::takes(const std::string& method, const std::string& path) const {
    if (router_.takes(method, path)) return true;
    return (method == "GET" || method == "HEAD") && (path == "/" || path == "/index.html") && read_static_file(pages_, "/index.html");
}

void FullBackend::watch_version() {
    // publishExcubitorRuntimeVersion: what this process runs is read once; the checkout on disk may move on.
    const auto resolve = [this] {
        Json build = resolve_build_version(*catalog_.get(), "excubitor", options_.root, *options_.env);
        versions_.set_build(build);
        return build;
    };
    const Json build = resolve();
    const std::string version = options_.boot.version == "unknown" ? runtime_version_of(build) : options_.boot.version;
    versions_.set_runtime(version);
    if (options_.on_version) options_.on_version(version);
    options_.log("excubitor.backend", 30, "Excubitor runtime version published",
                 Json{{"version", version},
                      {"versionSource", build.is_object() ? build["patch_source"] : Json("unversioned")},
                      {"gitHash", build.is_object() ? build["git_hash"] : Json(nullptr)}});
    const std::chrono::milliseconds again(positive_env(*options_.env, "EXCUBITOR_BUILD_VERSION_CACHE_MS", 60000));
    std::unique_lock lock(mutex_);
    while (!wake_.wait_for(lock, again, [this] { return stopping_; })) {
        lock.unlock();
        (void)resolve();
        lock.lock();
    }
}

} // namespace excubitor::backend
