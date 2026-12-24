// Domain: viewer
#include "viewer/worker.hpp"

#include "common/node_path.hpp"
#include "common/static_files.hpp"
#include "viewer/headers.hpp"
#include "viewer/rewrite.hpp"

#include <lapilli/crypto.hpp>
#include <lapilli/text.hpp>

#include <boost/beast/zlib/inflate_stream.hpp>

#include <algorithm>
#include <utility>

namespace excubitor::viewer {
namespace {

constexpr std::size_t kMostToRewrite = 16 * 1024 * 1024;
constexpr const char* kUnreachable = "このサービスへ接続できません。ExのMonitorで稼働状態を確認してください。";
constexpr const char* kNoDirectory = "Viewerの公開対象一覧を取得できません。";

ProxyAnswer answer_of(int status, const std::string& type, std::string body, HeaderFields more = {}) {
    more.emplace_back("content-type", type);
    return {.status = status, .headers = std::move(more), .body = std::move(body)};
}
ProxyAnswer plain(int status, const std::string& text) { return answer_of(status, "text/plain;charset=UTF-8", text); }
ProxyAnswer json(const Json& value, HeaderFields more = {}) { return answer_of(200, "application/json", lapilli::json::stringify(value), std::move(more)); }
ProxyAnswer redirect(const std::string& location) { return {.status = 308, .headers = {{"location", location}}, .body = {}}; }

bool reads(const ProxyRequest& request) { return request.method == "GET" || request.method == "HEAD"; }

ProxyOrigin origin_of(const Target& target) { return {false, target.upstream.bare_hostname(), target.upstream.effective_port()}; }

/** A gzip or zlib body open; null when it is neither whole nor within the limit. */
std::optional<std::string> inflated(const std::string& body, bool gzip) {
    namespace zlib = boost::beast::zlib;
    std::size_t start = 2;
    if (gzip) {
        const auto byte = [&body](std::size_t at) { return at < body.size() ? static_cast<unsigned char>(body[at]) : 0U; };
        if (byte(0) != 0x1f || byte(1) != 0x8b || byte(2) != 8) return std::nullopt;
        const unsigned flags = byte(3);
        start = 10;
        if ((flags & 4) != 0) start += 2 + byte(start) + 256 * byte(start + 1);
        for (const unsigned text : {8U, 16U}) {
            if ((flags & text) == 0) continue;
            const auto end = body.find('\0', start);
            if (end == std::string::npos) return std::nullopt;
            start = end + 1;
        }
        if ((flags & 2) != 0) start += 2;
    }
    if (start >= body.size()) return std::nullopt;
    zlib::inflate_stream stream;
    zlib::z_params state;
    state.next_in = body.data() + start;
    state.avail_in = body.size() - start;
    std::string out;
    std::string chunk(65536, '\0');
    boost::system::error_code ec;
    while (!ec) {
        state.next_out = chunk.data();
        state.avail_out = chunk.size();
        stream.write(state, zlib::Flush::sync, ec);
        out.append(chunk, 0, chunk.size() - state.avail_out);
        if (out.size() > kMostToRewrite) return std::nullopt;
        if (state.avail_in == 0 && state.avail_out != 0) break;
    }
    return ec == zlib::error::end_of_stream ? std::optional(std::move(out)) : std::nullopt;
}

using Rewrite = std::string (*)(std::string_view text, const Target& target, HttpHead& head);

/** How a body of this type is changed; null: it goes on as it is. */
Rewrite rewrite_of(const HttpHead& head) {
    const std::string* given = head.find("content-type");
    const std::string type = given == nullptr ? "" : lapilli::text::ascii_lower(*given);
    const auto has = [&type](const char* name) { return type.find(name) != std::string::npos; };
    if (has("text/html")) {
        return [](std::string_view text, const Target& target, HttpHead& headers) {
            return rewrite_html(text, target, headers, lapilli::crypto::base64_encode(lapilli::crypto::random_bytes(18)));
        };
    }
    if (has("javascript") || has("ecmascript")) return [](std::string_view text, const Target& target, HttpHead&) { return rewrite_modules(text, target); };
    if (has("text/css")) return [](std::string_view text, const Target& target, HttpHead&) { return rewrite_css(text, target); };
    return nullptr;
}

std::optional<ProxyTransform> change_answer(HttpHead& head, const Target& target) {
    to_viewer_head(head, target);
    const Rewrite rewrite = rewrite_of(head);
    const std::string* coding = head.find("content-encoding");
    const std::string encoding = coding == nullptr ? "" : lapilli::text::ascii_lower(*coding);
    const bool gzip = encoding == "gzip" || encoding == "x-gzip";
    // A service was asked for its plain body; one that sends another coding than these goes on as it is.
    if (rewrite == nullptr || (!encoding.empty() && encoding != "identity" && !gzip && encoding != "deflate")) return std::nullopt;
    const bool compressed = gzip || encoding == "deflate";
    return ProxyTransform{.limit = kMostToRewrite,
                          .apply =
                              [rewrite, target, gzip, compressed](std::string body, HttpHead& headers) {
                                  if (compressed) {
                                      auto opened = inflated(body, gzip);
                                      if (!opened) return body;
                                      body = std::move(*opened);
                                  }
                                  headers.erase("content-encoding");
                                  headers.erase("etag");
                                  headers.erase("content-md5");
                                  return rewrite(lapilli::text::sanitize_utf8(body), target, headers);
                              },
                          .too_long = plain(502, "Viewer document exceeds rewrite limit")};
}

} // namespace

Worker::Worker(WorkerOptions options)
    : options_(std::move(options)), proxy_({.port = options_.port,
                                            .name = "viewer worker",
                                            .decide = [this](ProxyRequest request) { return decide(std::move(request)); },
                                            .header_time = std::chrono::seconds(65),
                                            .request_time = std::chrono::seconds(95),
                                            .idle = std::chrono::seconds(300),
                                            .answer_time = std::chrono::seconds(30),
                                            .on_failure = options_.on_failure}) {}

ProxyDecision Worker::decide(ProxyRequest request) const {
    if (request.upgrade) return socket(request);
    const auto url = request.target.starts_with('/') ? lapilli::url::parse("http://viewer.invalid" + request.target) : std::nullopt;
    if (!url || url->hostname != "viewer.invalid") return bare_answer(400);
    try {
        return answer(request, *url);
    } catch (const std::exception&) {
        // Without a list that is good now, nothing is shown.
        return plain(503, kNoDirectory);
    }
}

ProxyDecision Worker::answer(const ProxyRequest& request, const lapilli::url::Url& url) const {
    const std::string& path = url.pathname;
    const std::string apps = "/viewer/apps/";
    if (path.starts_with(apps) && path.size() > apps.size()) {
        if (path.find('/', apps.size()) == std::string::npos) return redirect(path + "/" + url.search);
        return app(request, url);
    }
    if (reads(request)) {
        if (path == "/health") {
            (void)read_manifest(options_.manifest_file, options_.now_ms());
            return json(Json{{"ok", true}, {"component", "viewer-dmz"}});
        }
        if (path == "/") return redirect("/viewer/" + url.search);
        if (path == "/viewer") return redirect("/viewer/");
        if (path == "/api/v1/viewer/services") return json(Json{{"services", service_entries(read_manifest(options_.manifest_file, options_.now_ms()))}});
        if (path == "/viewer/") {
            // The Referer of what is opened from here says where it came from.
            const HeaderFields policy = {{"referrer-policy", "same-origin"}};
            const auto page = read_static_file(options_.page_folder, "/index.html");
            return page ? answer_of(200, "text/html; charset=UTF-8", page->body, policy)
                        : answer_of(503, "text/plain; charset=UTF-8", "Viewerのフロントエンドをビルドしてください。", policy);
        }
        if (path == "/viewer/runtime.js" || path == "/viewer/storage.js") {
            const auto script = read_static_file(options_.page_folder, path);
            if (!script) return plain(503, kNoDirectory);
            return answer_of(200, "text/javascript; charset=utf-8", script->body, {{"cache-control", "no-store"}});
        }
        if (path.starts_with("/assets/")) {
            if (auto file = read_static_file(options_.page_folder, path)) return answer_of(200, file->content_type, std::move(file->body));
        }
    }
    return plain(404, "Not found");
}

ProxyDecision Worker::app(const ProxyRequest& request, const lapilli::url::Url& url) const {
    const Manifest manifest = read_manifest(options_.manifest_file, options_.now_ms());
    const std::size_t start = sizeof("/viewer/apps/") - 1;
    const std::string code = url.pathname.substr(start, url.pathname.find('/', start) - start);
    if (code == "excubitor") return monitor(request, url.pathname, manifest.monitor);
    const Target* target = manifest.target(code);
    if (target == nullptr) return plain(404, "このサービスはViewerの対象外、またはWeb入口が未登録です。");
    if (const std::string* what = request.head.find("service-worker"); what != nullptr && *what == "script") return plain(403, "Service workers are disabled inside Viewer");
    if (request.method == "TRACE") return plain(405, "Method not allowed");
    auto path = upstream_path(request.target, *target);
    if (!path) return plain(400, "Invalid Viewer path");
    // Another service's page may read without the cookies, and change nothing.
    const bool cross = is_cross_app(request.head, *target);
    if (cross && !reads(request)) return plain(403, "別のアプリからの要求は受け付けません");
    HttpHead head = upstream_head(request.head, *target, !cross);
    // What fetch says of itself.
    head.set("sec-fetch-mode", "cors");
    for (const auto& [name, value] : HeaderFields{{"accept", "*/*"}, {"accept-language", "*"}, {"user-agent", "node"}}) {
        if (head.find(name) == nullptr) head.set(name, value);
    }
    ProxyAnswer unreachable = plain(502, kUnreachable);
    unreachable.close = true;
    return ProxyForward{.origin = origin_of(*target),
                        .target = std::move(*path),
                        .head = std::move(head),
                        .on_answer = [target = *target](int, HttpHead& given) { return change_answer(given, target); },
                        .unreachable = std::move(unreachable)};
}

ProxyDecision Worker::monitor(const ProxyRequest& request, const std::string& path, const Json& snapshot) const {
    if (!reads(request)) return plain(405, "Method not allowed");
    if (snapshot.is_null()) return plain(503, "Monitorの表示情報を取得できません。");
    const HeaderFields fresh = {{"cache-control", "no-store"}};
    if (path == "/viewer/apps/excubitor/snapshot") return json(snapshot, fresh);
    if (path != "/viewer/apps/excubitor/") return plain(404, "Not found");
    const auto page = read_static_file(options_.page_folder, "/monitor.html");
    return page ? answer_of(200, "text/html; charset=UTF-8", page->body, fresh) : plain(503, kNoDirectory);
}

ProxyDecision Worker::socket(const ProxyRequest& request) const {
    const std::string apps = "/viewer/apps/";
    const auto end = request.target.starts_with(apps) ? request.target.find('/', apps.size()) : std::string::npos;
    if (end == std::string::npos) return bare_answer(404);
    try {
        const Manifest manifest = read_manifest(options_.manifest_file, options_.now_ms());
        const Target* target = manifest.target(request.target.substr(apps.size(), end - apps.size()));
        if (target == nullptr) return bare_answer(404);
        auto path = upstream_path(request.target, *target);
        if (!path) return ProxyDrop{};
        HttpHead head = upstream_head(request.head, *target, true);
        head.set("connection", "Upgrade");
        head.set("upgrade", "websocket");
        return ProxyForward{.origin = origin_of(*target), .target = std::move(*path), .head = std::move(head), .on_answer = {}, .unreachable = bare_answer(502)};
    } catch (const std::exception&) {
        return bare_answer(503);
    }
}

} // namespace excubitor::viewer
