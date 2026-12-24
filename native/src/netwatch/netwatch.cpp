// Domain: network-watch
#include "netwatch/netwatch.hpp"

#include <lapilli/fs.hpp>

#include <chrono>

namespace excubitor::netwatch {
namespace {

using lapilli::Json;
using std::chrono::milliseconds;

/** How many readings of the connections a packet waits for its own. */
constexpr int kWaitPolls = 3;
constexpr std::size_t kMostWaiting = 2000;
/** While there is nothing to do; reconcile() wakes the task. */
constexpr milliseconds kIdle = std::chrono::hours(1);

} // namespace

Netwatch::Netwatch(NetwatchOptions options)
    : options_(std::move(options)),
      capture_({
          options_.create,
          [this](int generation, const std::string& line) { on_line(generation, line); },
          [this](int generation, const process::LineChildExit& exit) {
              std::lock_guard lock(mutex_);
              capture_.exited(generation, exit);
          },
          [this] {
              if (destinations_) destinations_->public_observed = destinations_->public_without_country = 0;
          },
          options_.now_ms,
          options_.log,
      }),
      reconcile_task_({[this] { reconcile(); }, [this] { return options_.reconcile_every; },
                       [this](const std::string& error) { options_.log(40, "netwatch: reconcile failed", Json{{"err", error}}); }}),
      poll_task_({[this] { poll_connections(); },
                  [this] {
                      std::lock_guard lock(mutex_);
                      return poll_ms_ > 0 ? milliseconds(poll_ms_) : kIdle;
                  },
                  [this](const std::string& error) {
                      std::lock_guard lock(mutex_);
                      attribution_.state = "failed";
                      attribution_.reason = error;
                  }}),
      overlay_task_({[this] { write_overlay(); },
                     [this] {
                         std::lock_guard lock(mutex_);
                         return overlay_.file.empty() ? kIdle : milliseconds(overlay_.interval_ms);
                     },
                     [this](const std::string& error) { options_.log(40, "netwatch: overlay write failed", Json{{"err", error}}); }}) {}

Netwatch::~Netwatch() { stop(); }

void Netwatch::start() {
    reconcile_task_.start();
    poll_task_.start();
    overlay_task_.start();
}

void Netwatch::stop() {
    cancel_ = true;
    reconcile_task_.stop();
    poll_task_.stop();
    overlay_task_.stop();
    {
        std::lock_guard lock(mutex_);
        capture_.stop();
        use_attribution(false, 0);
    }
    drop_finished();
    // The last list must not go on saying that the capture runs.
    try {
        write_overlay();
    } catch (const std::exception& error) {
        options_.log(40, "netwatch: overlay write failed", Json{{"err", error.what()}});
    }
    std::lock_guard lock(mutex_);
    overlay_ = {};
}

void Netwatch::reconcile() {
    drop_finished();
    std::optional<Settings> settings;
    std::string unusable;
    try {
        settings = resolve_settings(options_.catalog(), *options_.env, options_.root);
    } catch (const std::exception& error) {
        unusable = std::string("設定が不正: ") + error.what();
    }
    bool retire_overlay = false;
    bool wake_overlay = false;
    bool wake_poll = false;
    {
        std::lock_guard lock(mutex_);
        const long long polled = poll_ms_;
        if (settings && settings->capture) {
            const auto& capture = *settings->capture;
            if (!destinations_) destinations_.emplace(capture.max_destinations, capture.home_country, capture.dns_ttl_ms);
            home_country_ = capture.home_country;
            destinations_->set_home_country(capture.home_country);
            policy_ = settings->policy;
            use_attribution(true, settings->owner_poll_ms);
            // Only a node that captures writes the list.
            wake_overlay = overlay_.file != settings->overlay.file || overlay_.interval_ms != settings->overlay.interval_ms;
            overlay_ = settings->overlay;
            capture_.reconcile(settings->capture, {});
        } else {
            if (settings) capture_.reconcile(std::nullopt, settings->disabled_reason);
            else capture_.fail(unusable);
            use_attribution(false, 0);
            retire_overlay = !overlay_.file.empty();
        }
        wake_poll = poll_ms_ != 0 && poll_ms_ != polled;
    }
    if (retire_overlay) {
        write_overlay();
        std::lock_guard lock(mutex_);
        overlay_ = {};
    }
    if (wake_overlay) overlay_task_.wake();
    if (wake_poll) poll_task_.wake();
}

void Netwatch::drop_finished() {
    std::vector<std::unique_ptr<CaptureChild>> finished;
    {
        std::lock_guard lock(mutex_);
        finished = capture_.take_finished();
    }
}

void Netwatch::on_line(int generation, const std::string& line) {
    const auto seen = parse_tshark_line(line);
    std::lock_guard lock(mutex_);
    if (!capture_.line(generation)) return;
    if (!seen) {
        ++unparsed_;
        return;
    }
    if (!destinations_) return;
    if (destinations_->apply(*seen) != nullptr && seen->local && owners_ && attribution_.state == "running") {
        owners_->observe(*destinations_, seen->remote, *seen->local, options_.now_ms());
    }
}

void Netwatch::use_attribution(bool capturing, long long poll_ms) {
    const auto off = [this](const char* state, std::optional<std::string> reason) {
        poll_ms_ = 0;
        if (owners_) owners_->reset();
        attribution_.state = state;
        attribution_.reason = std::move(reason);
    };
    if (!capturing) return off("off", std::nullopt);
    if (poll_ms == 0) return off("off", "netwatch.detect.owner_poll_sec=0");
    if (!options_.windows) return off("unsupported", "Windows 以外は送信元プロセスを特定しない");
    if (!owners_) owners_.emplace(poll_ms * kWaitPolls, kMostWaiting);
    if (poll_ms_ == poll_ms) return;
    poll_ms_ = poll_ms;
    attribution_.state = "running";
    attribution_.reason.reset();
}

void Netwatch::poll_connections() {
    {
        std::lock_guard lock(mutex_);
        if (poll_ms_ == 0) return;
    }
    const auto text = options_.read_connections(cancel_);
    if (!text) {
        std::lock_guard lock(mutex_);
        if (poll_ms_ == 0) return;
        attribution_.state = "failed";
        attribution_.reason = "接続表 (netstat -ano) を読めなかった";
        return;
    }
    ConnectionTable table(parse_netstat(*text));
    auto roots = options_.service_roots();
    roots.insert(roots.begin(), {"excubitor", options_.own_pid});
    OwnerResolver resolver(options_.processes(), roots);
    std::lock_guard lock(mutex_);
    // Switched off while the table was read.
    if (poll_ms_ == 0 || !owners_ || !destinations_) return;
    const long long now = options_.now_ms();
    owners_->refresh(*destinations_, std::move(table), std::move(resolver), now);
    attribution_.state = "running";
    attribution_.reason.reset();
    attribution_.last_refresh_ms = now;
}

void Netwatch::write_overlay() {
    std::lock_guard writing(overlay_mutex_);
    OverlaySettings overlay;
    std::optional<NetwatchSnapshot> snapshot;
    {
        std::lock_guard lock(mutex_);
        if (overlay_.file.empty()) return;
        overlay = overlay_;
        snapshot = snapshot_locked();
    }
    const std::string text = render_list_view(*snapshot, overlay.max_rows, overlay.include_public, local_clock);
    const std::string written = overlay.file + '\n' + text;
    if (written == overlay_written_) return;
    lapilli::fs::write_file_atomic(lapilli::fs::from_utf8(overlay.file), text);
    overlay_written_ = written;
}

NetwatchSnapshot Netwatch::snapshot_locked() const {
    NetwatchSnapshot out;
    out.status = capture_.status();
    out.home_country = home_country_;
    out.unparsed_lines = unparsed_;
    out.attribution = attribution_;
    if (owners_) {
        out.attribution.attributed = owners_->attributed;
        out.attribution.expired = owners_->expired;
        out.attribution.pending = static_cast<long long>(owners_->waiting());
    }
    if (!destinations_) return out;
    out.public_observed = destinations_->public_observed;
    out.public_without_country = destinations_->public_without_country;
    for (auto& destination : destinations_->list()) out.destinations.push_back(assess(std::move(destination), policy_));
    return out;
}

NetwatchSnapshot Netwatch::snapshot() const {
    std::lock_guard lock(mutex_);
    return snapshot_locked();
}

void Netwatch::record_dns(const DnsAnswer& answer) {
    std::lock_guard lock(mutex_);
    if (destinations_) destinations_->record_dns(answer, options_.now_ms());
}

} // namespace excubitor::netwatch
