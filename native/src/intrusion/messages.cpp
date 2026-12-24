// Domain: intrusion
#include "intrusion/messages.hpp"

#include "process/process_log.hpp"

namespace excubitor::intrusion {

std::string denial_message(const std::string& site, const Access& access, const std::string& reason) {
    return "不正アクセス監視: 不審な通信を検知しました（入口全体の遮断なし）\n拠点: " + site + "\n対象サービス: " + access.service + "\n検知: " + reason +
           "\n時刻: " + process::iso_time(access.at) + "\n許可国の通常アクセスを継続します。詳細はアクセスログを確認してください。";
}

std::string incident_message(const Incident& incident) {
    return "不正アクセス監視: 公開入口を遮断しました\n拠点: " + incident.site + "\n対象サービス: " + incident.service + "\n検知: " + incident.reason +
           "\n時刻: " + process::iso_time(incident.at) + "\nCloudflare遮断確認: " + incident.containment +
           "\n記録保存: " + (incident.persistence_failed ? "失敗（公開停止を継続）" : "保存済み") + "\nIncident: " + incident.id +
           "\n自動復旧はしません。管理用の接続から調査してください。";
}

} // namespace excubitor::intrusion
