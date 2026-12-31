// Domain: startup-preflight
#include "preflight/report.hpp"

#include <algorithm>
#include <array>

namespace excubitor::preflight {

std::string_view to_string(Status status) noexcept {
    switch (status) {
        case Status::ok: return "ok";
        case Status::warn: return "warn";
        case Status::unknown: return "unknown";
        case Status::fail: return "fail";
    }
    return "unknown";
}

std::string_view to_string(Result result) noexcept {
    switch (result) {
        case Result::pass: return "pass";
        case Result::unknown: return "unknown";
        case Result::fail: return "fail";
    }
    return "unknown";
}

Result result_of(const Checks& checks) noexcept {
    Result result = Result::pass;
    for (const Check& check : checks) {
        if (check.status == Status::fail) return Result::fail;
        if (check.status == Status::unknown) result = Result::unknown;
    }
    return result;
}

Result result_of(const Report& report) noexcept {
    Result result = Result::pass;
    for (const Target& target : report.targets) {
        if (target.requested) result = std::max(result, result_of(target.checks));
    }
    return result;
}

int exit_code(Result result) noexcept {
    switch (result) {
        case Result::pass: return 0;
        case Result::fail: return 1;
        case Result::unknown: return 3;
    }
    return 3;
}

Json to_json(const Report& report) {
    const Result result = result_of(report);
    std::array<std::size_t, 4> counts{};
    Json targets = Json::array();
    for (const Target& target : report.targets) {
        Json checks = Json::array();
        for (const Check& check : target.checks) {
            if (target.requested) ++counts[static_cast<std::size_t>(check.status)];
            checks.push_back(Json{{"id", check.id},
                                  {"status", to_string(check.status)},
                                  {"subject", check.subject},
                                  {"message", check.message}});
        }
        targets.push_back(Json{{"kind", target.kind == Target::Kind::excubitor ? "excubitor" : "service"},
                               {"code", target.code},
                               {"runtime", target.runtime},
                               {"requested", target.requested},
                               {"result", to_string(result_of(target.checks))},
                               {"checks", std::move(checks)}});
    }
    const auto count = [&counts](Status status) { return counts[static_cast<std::size_t>(status)]; };
    return Json{{"schema", kSchema},
                {"result", to_string(result)},
                {"ok", result == Result::pass},
                {"checked_at", report.checked_at},
                {"environment", report.environment},
                {"external", report.external},
                {"summary", Json{{"targets", report.targets.size()},
                                 {"ok", count(Status::ok)},
                                 {"warn", count(Status::warn)},
                                 {"unknown", count(Status::unknown)},
                                 {"fail", count(Status::fail)}}},
                {"targets", std::move(targets)}};
}

std::string render(const Report& report) {
    std::string out = "result=" + std::string(to_string(result_of(report))) + "\n";
    for (const Target& target : report.targets) {
        const auto shown = std::count_if(target.checks.begin(), target.checks.end(),
                                         [](const Check& check) { return check.status != Status::ok; });
        out += "\n" + target.code + ": " + std::string(to_string(result_of(target.checks))) + " (" +
               std::to_string(target.checks.size()) + " 項目を確認" + (target.requested ? "" : "、依存先") + ")\n";
        if (shown == 0) continue;
        for (const Check& check : target.checks) {
            if (check.status == Status::ok) continue;
            out += "  [" + std::string(to_string(check.status)) + "] " + check.id +
                   (check.subject.empty() ? "" : " " + check.subject) + ": " + check.message + "\n";
        }
    }
    return out;
}

} // namespace excubitor::preflight
