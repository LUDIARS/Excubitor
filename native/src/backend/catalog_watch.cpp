// Domain: http-api
#include "backend/catalog_watch.hpp"

#include <lapilli/fs.hpp>

#include <exception>
#include <filesystem>
#include <system_error>
#include <utility>

namespace excubitor::backend {

std::string file_signature(const std::string& path) {
    std::error_code ec;
    const auto file = lapilli::fs::from_utf8(path);
    const auto status = std::filesystem::status(file, ec);
    if (status.type() == std::filesystem::file_type::not_found) return "missing";
    if (ec) return "error:" + ec.message();
    const auto size = std::filesystem::file_size(file, ec);
    if (ec) return "error:" + ec.message();
    const auto time = std::filesystem::last_write_time(file, ec);
    if (ec) return "error:" + ec.message();
    return std::to_string(size) + ":" + std::to_string(time.time_since_epoch().count());
}

CatalogWatch::CatalogWatch(CatalogWatchDeps deps) : deps_(std::move(deps)) {}

CatalogWatch::~CatalogWatch() { stop(); }

void CatalogWatch::rediscover(Clock::time_point now) {
    next_discover_ = now + deps_.discover_interval;
    try {
        files_ = deps_.discover();
    } catch (const std::exception& error) {
        // Keep watching the files known so far; the next discovery tries again.
        deps_.log(40, "catalog watch discovery failed", error.what());
    }
}

std::map<std::string, std::string> CatalogWatch::snapshot() const {
    std::map<std::string, std::string> out;
    for (const auto& file : files_) out[file] = deps_.signature(file);
    return out;
}

void CatalogWatch::prime(Clock::time_point now) {
    rediscover(now);
    signatures_ = snapshot();
    changed_at_.reset();
}

bool CatalogWatch::step(Clock::time_point now) {
    if (now >= next_discover_) rediscover(now);
    auto current = snapshot();
    if (current != signatures_) {
        signatures_ = std::move(current);
        changed_at_ = now;  // a further change restarts the debounce
        return false;
    }
    if (!changed_at_ || now - *changed_at_ < deps_.debounce) return false;
    changed_at_.reset();
    try {
        deps_.on_change();
    } catch (const CatalogDeferred&) {
        changed_at_ = now;
        return false;
    } catch (const std::exception& error) {
        deps_.log(40, "catalog change handler failed", error.what());
    }
    return true;
}

std::chrono::milliseconds CatalogWatch::next_wait() const {
    return changed_at_ ? deps_.debounce : deps_.stat_interval;
}

void CatalogWatch::start() {
    if (thread_.joinable()) return;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopping_ = false;
    }
    prime(Clock::now());
    thread_ = std::thread([this] {
        for (;;) {
            {
                std::unique_lock<std::mutex> lock(mutex_);
                if (wake_.wait_for(lock, next_wait(), [this] { return stopping_; })) return;
            }
            step(Clock::now());
        }
    });
}

void CatalogWatch::stop() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopping_ = true;
    }
    wake_.notify_all();
    if (thread_.joinable()) thread_.join();
}

} // namespace excubitor::backend
