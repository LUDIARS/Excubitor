// Domain: release
#include "release/launcher.hpp"

#include <lapilli/text.hpp>

#include <algorithm>

namespace excubitor::release {
namespace {

std::string back_slashes(std::string text) {
    std::replace(text.begin(), text.end(), '/', '\\');
    return text;
}

} // namespace

std::string start_bat(const LauncherOptions& options) {
    const std::string node = options.bundled_node ? "\"%ROOT%runtime\\node.exe\"" : options.start_cmd;
    return lapilli::text::js_join({"@echo off", "setlocal", "set \"ROOT=%~dp0\"", "set \"PATH=%ROOT%bin;%PATH%\"", "pushd \"%ROOT%app\"",
                                   node + " " + back_slashes(lapilli::text::js_join(options.start_args, " ")) + " %*", "set \"EXITCODE=%ERRORLEVEL%\"", "popd", "exit /b %EXITCODE%", ""},
                                  "\r\n");
}

std::string start_sh(const LauncherOptions& options) {
    const std::string node = options.bundled_node ? "\"$ROOT/runtime/node\"" : options.start_cmd;
    return lapilli::text::js_join({"#!/usr/bin/env sh", "set -e", "ROOT=\"$(cd \"$(dirname \"$0\")\" && pwd)\"", "export PATH=\"$ROOT/bin:$PATH\"", "cd \"$ROOT/app\"",
                                   "exec " + node + " " + lapilli::text::js_join(options.start_args, " ") + " \"$@\"", ""},
                                  "\n");
}

std::string shim_bat(const CliBin& bin, bool bundled_node) {
    const std::string node = bundled_node ? "\"%~dp0..\\runtime\\node.exe\"" : "node";
    return "@echo off\r\n" + node + " \"" + back_slashes("%~dp0../" + bin.subdir + "/" + bin.entry) + "\" %*\r\n";
}

std::string shim_sh(const CliBin& bin, bool bundled_node) {
    const std::string node = bundled_node ? "\"$DIR/../runtime/node\"" : "node";
    return "#!/usr/bin/env sh\nDIR=\"$(cd \"$(dirname \"$0\")\" && pwd)\"\nexec " + node + " \"$DIR/../" + bin.subdir + "/" + bin.entry + "\" \"$@\"\n";
}

std::string readme(const LauncherOptions& options) {
    std::vector<std::string> lines{options.display_name + " (" + options.name + ") v" + options.version, std::string(48, '='), "",
                                   "自己完結ランナブル配布物 (LUDIARS Excubitor release)。", "",
                                   "# 起動", "  Windows : start.bat をダブルクリック (または cmd で実行)", "  macOS/Linux : ./start.sh", ""};
    const auto add = [&lines](std::initializer_list<std::string> more) { lines.insert(lines.end(), more); };
    if (!options.bundled_node) add({"# 前提", "  Node.js 22+ が PATH にあること (ランタイムは同梱していない)。", ""});
    if (!options.cli_bins.empty()) {
        add({"# 同梱ツール (起動時に PATH へ追加される)"});
        for (const auto& bin : options.cli_bins) add({"  - " + bin.name + "  (" + bin.subdir + ")"});
        add({""});
    }
    if (!options.readme_notes.empty()) {
        add({"# セットアップ"});
        for (const auto& note : options.readme_notes) add({"  " + note});
        add({""});
    }
    add({"# 構成", "  app/        : 起動エントリ (primary)", "  packages/   : 同梱 lib / cli", "  bin/        : 同梱 cli の PATH shim", "  VERSION.json: ビルド時の各 component の commit", ""});
    return lapilli::text::js_join(lines, "\n");
}

} // namespace excubitor::release
