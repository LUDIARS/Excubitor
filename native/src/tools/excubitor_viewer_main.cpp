// Domain: viewer
// excubitor-viewer: the combined viewer's worker (dist/viewer/worker.js in Node), started by the supervisor from the checkout as
// catalog service excubitor-viewer-dmz. The port comes from EXCUBITOR_VIEWER_DMZ_PORT, which the supervisor takes from the catalog.
#include "common/env.hpp"
#include "common/number_text.hpp"
#include "viewer/worker.hpp"

#include <lapilli/fs.hpp>

#ifdef _WIN32
#include <windows.h>
#endif

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <filesystem>
#include <string>
#include <thread>

namespace {

std::atomic<bool> g_stopping{false};

#ifdef _WIN32
BOOL WINAPI on_console_event(DWORD) {
    g_stopping = true;
    return TRUE;
}
#else
void on_signal(int) { g_stopping = true; }
#endif

int fail(const std::string& why) {
    std::fprintf(stderr, "excubitor-viewer: %s\n", why.c_str());
    return 1;
}

/** 1 .. 65535, else 0. */
int catalog_port() {
    const std::string text = excubitor::env::get("EXCUBITOR_VIEWER_DMZ_PORT").value_or("");
    if (text.empty() || text.size() > 5 || text.find_first_not_of("0123456789") != std::string::npos) return 0;
    const int port = excubitor::require_integer<int>(text);
    return port <= 65535 ? port : 0;
}

} // namespace

int main() {
    const int port = catalog_port();
    if (port == 0) return fail("Catalog DMZ port is required");
    std::error_code ec;
    if (!std::filesystem::is_regular_file("frontend/dist-dmz/index.html", ec)) return fail("frontend/dist-dmz/index.html is missing; build the frontend first");
#ifdef _WIN32
    SetConsoleCtrlHandler(on_console_event, TRUE);
#else
    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);
#endif
    try {
        excubitor::viewer::Worker worker({.port = port,
                                          .manifest_file = "data/viewer-manifest.json",
                                          .page_folder = "frontend/dist-dmz",
                                          .now_ms = [] {
                                              const auto now = std::chrono::system_clock::now().time_since_epoch();
                                              return static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(now).count());
                                          },
                                          .on_failure = [](const std::string& message) { std::fprintf(stderr, "excubitor-viewer: %s\n", message.c_str()); }});
        worker.start();
        while (!g_stopping) std::this_thread::sleep_for(std::chrono::milliseconds(200));
        worker.stop();
    } catch (const std::exception& error) {
        return fail(error.what());
    }
    return 0;
}
