// Domain: http-api
// The Excubitor features behind the HTTP API of excubitor-backend, put together once here: the routes
// (backend/api_router), what they read, the threads that work for them, and the built page of
// frontend/dist. excubitor_backend_main.cpp owns the process (data lease, listener, catalog reading, stop) and
// hands this the requests that its own scoped handlers do not take.
//
// Only the backend that the supervisor started has one: not the read-only diagnostics and not EXCUBITOR_RESTRICTED=1.
#pragma once

#include "backend/health_cache.hpp"
#include "backend/http_relay.hpp"
#include "chain/service_node.hpp"
#include "common/env.hpp"

#include <lapilli/json.hpp>

#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace excubitor::backend {

/** A pino-shaped log line of the named logger. */
using NamedLog = std::function<void(const std::string& logger, int level, const std::string& message, const lapilli::Json& fields)>;

struct FullBackendOptions {
    /** The Excubitor checkout. */
    std::string root;
    /** data/excubitor.sqlite, its tables made already. */
    std::string db_path;
    BootInfo boot;
    const env::Reader* env = nullptr;
    NamedLog log;
    /** False (a safe boot, or not started by the supervisor): services are shown, and nothing starts or stops one. */
    bool control = false;
    /** The settings and Vault pages change them (secrets::settings_entrance). Needs `control`. */
    bool edits_settings = false;
    /** The entrance for the other services on this machine; nullopt keeps it shut. Needs `control`. */
    std::optional<chain::ServiceLink> service_link;
    /** The catalog those services are let act on; the default is the last one of use_catalog(). */
    std::function<std::shared_ptr<const lapilli::Json>()> linked_catalog;
    /** The version this process runs, once it is known (from git, a moment after start()). */
    std::function<void(const std::string& version)> on_version;
    /** After each health round. */
    std::function<void()> on_monitor_round;
};

/**
 * Lifetime: use_catalog() once, start(), requests, stop(). Everything the options point to outlives it.
 * Thread-safety: use_catalog() and answer() from any thread; start() and stop() from the one that owns it.
 */
class FullBackend {
public:
    /** Throws when the database cannot be used. */
    explicit FullBackend(FullBackendOptions options);
    ~FullBackend();
    FullBackend(const FullBackend&) = delete;
    FullBackend& operator=(const FullBackend&) = delete;

    /** The catalog as it was just read; the parts follow it. */
    void use_catalog(lapilli::Json catalog);
    void start();
    /**
     * Ends the threads. Requests may still come in while it runs. False: an operation (a build, say) is still at work, and
     * the process should end without waiting for it.
     */
    bool stop();

    /** A route's answer or a file of the built page; nullopt when there is neither. */
    [[nodiscard]] std::optional<LocalResponse> answer(const HttpRequest& request) const;
    /** True for what the routes answer, and for "/" when frontend/dist holds a page: these are not left to the scoped handlers. */
    [[nodiscard]] bool takes(const std::string& method, const std::string& path) const;

private:
    struct Parts;
    std::unique_ptr<Parts> parts_;
};

/** readPositiveIntEnv(name, fallback) for a decimal value. */
long long positive_env(const env::Reader& env, const char* name, long long fallback);

} // namespace excubitor::backend
