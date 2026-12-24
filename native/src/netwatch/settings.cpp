// Domain: network-watch
// @spec Network watch (通信監視)
#include "netwatch/settings.hpp"

#include "common/node_path.hpp"

#include <lapilli/text.hpp>

namespace excubitor::netwatch {

Settings resolve_settings(const lapilli::Json& catalog, const env::Reader& env, const std::string& cwd) {
    using lapilli::text::js_trim;
    const auto& config = catalog.at("netwatch");
    const auto& overlay = config.at("overlay");
    const auto& detect = config.at("detect");
    const auto trimmed = [](const lapilli::Json& object, const char* key) { return js_trim(object.at(key).get<std::string>()); };

    Settings out;
    if (!trimmed(overlay, "file").empty()) out.overlay.file = node_path::resolve(cwd, overlay.at("file").get<std::string>());
    out.overlay.max_rows = overlay.at("max_rows").get<std::size_t>();
    out.overlay.include_public = overlay.at("include") == "public";
    out.overlay.interval_ms = overlay.at("interval_sec").get<long long>() * 1000;
    out.owner_poll_ms = detect.at("owner_poll_sec").get<long long>() * 1000;
    for (const auto& port : detect.at("allowed_ports")) out.policy.allowed_ports.insert(port.get<int>());
    for (const auto& domain : detect.at("trusted_domains")) {
        std::string name = lapilli::text::ascii_lower(js_trim(domain.get<std::string>()));
        if (name.ends_with('.')) name.pop_back();
        if (!name.empty()) out.policy.trusted_domains.push_back(std::move(name));
    }

    const std::string capture_interface = js_trim(env.get("EXCUBITOR_NETWATCH_INTERFACE").value_or(""));
    if (!config.at("enabled").get<bool>()) out.disabled_reason = "netwatch.enabled=false";
    else if (capture_interface.empty()) out.disabled_reason = "EXCUBITOR_NETWATCH_INTERFACE 未設定";
    if (!out.disabled_reason.empty()) return out;

    CaptureSettings capture;
    capture.executable = js_trim(env.get("EXCUBITOR_NETWATCH_TSHARK").value_or(""));
    if (capture.executable.empty()) capture.executable = "tshark";
    const std::string filter = trimmed(config, "capture_filter");
    capture.args = tshark_args(capture_interface, filter.empty() ? kDefaultCaptureFilter : filter, trimmed(config, "name_resolution"));
    capture.home_country = config.at("home_country").get<std::string>();
    capture.max_destinations = config.at("max_destinations").get<std::size_t>();
    capture.dns_ttl_ms = config.at("dns_ttl_sec").get<long long>() * 1000;
    capture.restart_after_ms = config.at("restart_after_min").get<long long>() * 60000;
    capture.retry_after_ms = config.at("retry_after_sec").get<long long>() * 1000;
    out.capture = std::move(capture);
    return out;
}

} // namespace excubitor::netwatch
