// Domain: viewer
// The viewer worker (src/viewer/worker.ts, dmz-router.ts, router.ts, proxy.ts, websocket.ts): a program of its own on 127.0.0.1 that
// the tunnel leads the combined viewer to. It has the viewer's page, the services of data/viewer-manifest.json below
// /viewer/apps/<code>/ and nothing of Excubitor's management. spec/feature/viewer-dmz.md
#pragma once

#include "common/reverse_proxy.hpp"
#include "viewer/manifest.hpp"

#include <functional>
#include <string>

namespace excubitor::viewer {

struct WorkerOptions {
    /** 0: any free one (tests). */
    int port = 0;
    /** data/viewer-manifest.json */
    std::string manifest_file;
    /** frontend/dist-dmz */
    std::string page_folder;
    std::function<long long()> now_ms;
    /** Told what was thrown while a connection was served; only that connection ends. May be empty. */
    std::function<void(const std::string& message)> on_failure = {};
};

class Worker {
public:
    explicit Worker(WorkerOptions options);

    /** Throws when the port cannot be opened. */
    void start() { proxy_.start(); }
    void stop() { proxy_.stop(); }
    [[nodiscard]] int port() const { return proxy_.port(); }

private:
    ProxyDecision decide(ProxyRequest request) const;
    ProxyDecision answer(const ProxyRequest& request, const lapilli::url::Url& url) const;
    ProxyDecision app(const ProxyRequest& request, const lapilli::url::Url& url) const;
    ProxyDecision monitor(const ProxyRequest& request, const std::string& path, const Json& snapshot) const;
    ProxyDecision socket(const ProxyRequest& request) const;

    WorkerOptions options_;
    ReverseProxy proxy_;
};

} // namespace excubitor::viewer
