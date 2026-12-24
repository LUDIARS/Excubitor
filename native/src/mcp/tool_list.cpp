// Domain: mcp-server
#include "mcp/tool_list.hpp"

#include <utility>

namespace excubitor::mcp {
namespace {

// One tool a line as tools/list gives it, but for "execution" (the same for all) and, on a tool with arguments, the
// end of its schema ("additionalProperties" and "$schema").
constexpr const char* kTools[] = {
    R"~({"name":"excubitor_site_coverage","description":"このツールが接続する拠点の担当サービスと死活を取得、または担当設定を変更する。AWSも通常の拠点として扱う。setはこの拠点だけに適用し、起動停止やデプロイは行わない。遠隔拠点の設定にはその拠点のExへ接続する。","inputSchema":{"properties":{"action":{"type":"string","enum":["list","set"]},"code":{"type":"string","minLength":1,"description":"set時のサービスコード"},"covered":{"type":["boolean","null"],"description":"set時にtrue=担当、false=担当外、null=catalog既定"}},"required":["action"]}})~",
    R"~({"name":"excubitor_terminal_connections","description":"登録済みSSH接続先を一覧表示。認証情報の値は返さない。","inputSchema":{}})~",
    R"~({"name":"excubitor_terminal_exec","description":"登録済み接続先で非対話コマンドを1回実行。ユーザーが許可した作業だけに使用。各実行は独立したshell。LAN/VPN以外はSSH鍵必須。失敗・時間切れ時は結果不明として自動再送しない。サービスの起動停止は従来のEx操作を使う。","inputSchema":{"properties":{"id":{"type":"string","format":"uuid"},"command":{"type":"string","minLength":1,"maxLength":16384},"timeoutMs":{"type":"integer","minimum":1000,"maximum":120000,"default":30000}},"required":["id","command"]}})~",
    R"~({"name":"excubitor_aws_compute_submit","description":"登録済み AWS 実行先とランナーにジョブを投入する。入力は秘密を含まない参照や値に限る。","inputSchema":{"properties":{"target_id":{"type":"string","pattern":"^[A-Za-z0-9][A-Za-z0-9_-]{0,63}$"},"job_id":{"type":"string","pattern":"^[A-Za-z0-9][A-Za-z0-9_.:-]{0,127}$"},"runner":{"$ref":"#/properties/target_id"},"inputs":{"type":"object","additionalProperties":{"type":"string"}},"deadline":{"type":"string","format":"date-time"}},"required":["target_id","job_id","runner","deadline"]}})~",
    R"~({"name":"excubitor_aws_compute_status","description":"AWS 計算ジョブの観測結果と解放状態を取得する。","inputSchema":{"properties":{"operation_id":{"type":"string","format":"uuid"}},"required":["operation_id"]}})~",
    R"~({"name":"excubitor_aws_compute_cancel","description":"AWS 計算ジョブの停止を要求する。解放は後続の状態取得で確認する。","inputSchema":{"properties":{"operation_id":{"type":"string","format":"uuid"}},"required":["operation_id"]}})~",
    R"~({"name":"excubitor_aws_compute_list","description":"AWS 計算ジョブの履歴を取得する。","inputSchema":{"properties":{"active":{"type":"boolean"},"limit":{"type":"integer","minimum":1,"maximum":100},"offset":{"type":"integer","minimum":0,"maximum":1000000}}}})~",
    R"~({"name":"excubitor_list_services","description":"LUDIARS 全サービスの一覧と死活 state (running/stopped/crashed/unknown)、 port、 git を返す。","inputSchema":{}})~",
    R"~({"name":"excubitor_service_detail","description":"単一サービスの詳細 (state / git / version / port / instance)。","inputSchema":{"properties":{"code":{"type":"string","description":"サービスコード (例: concordia, memoria-server)"}},"required":["code"]}})~",
    R"~({"name":"excubitor_recent_logs","description":"インメモリリングの直近ログを取得する。 code 指定で 1 サービス、 省略で全サービス横断。 codes で複数指定可。","inputSchema":{"properties":{"code":{"type":"string","description":"単一サービスに絞る場合のコード"},"codes":{"type":"array","items":{"type":"string"},"description":"複数サービスに絞る場合のコード配列 (横断)"},"limit":{"type":"integer","exclusiveMinimum":0,"maximum":5000,"description":"最大行数 (既定 300)"}}}})~",
    R"~({"name":"excubitor_query_logs","description":"Vestigium JSONL / Parquet の履歴ログを期間指定で検索する。","inputSchema":{"properties":{"codes":{"type":"array","items":{"type":"string"},"description":"絞り込むサービスコード配列 (省略で全サービス)"},"from":{"type":"string","description":"開始時刻 (UTC ISO 8601 または epoch milliseconds)"},"to":{"type":"string","description":"終了時刻 (UTC ISO 8601 または epoch milliseconds)"},"level":{"type":"string","enum":["trace","debug","info","warn","error","fatal"]},"contains":{"type":"string","maxLength":1000,"description":"メッセージの部分一致"},"limit":{"type":"integer","exclusiveMinimum":0,"maximum":5000,"description":"最大件数 (既定 300)"}},"required":["from","to"]}})~",
    R"~({"name":"excubitor_llm_logs","description":"LLM 使用ログを全サービス横断で取得する。通常ログとは別の llm channel に記録されたプロンプト・トークン数・コストを返す。codes で絞り込み可。","inputSchema":{"properties":{"codes":{"type":"array","items":{"type":"string"},"description":"絞り込むサービスコード配列 (省略で全サービス)"},"limit":{"type":"integer","exclusiveMinimum":0,"maximum":5000,"description":"最大件数 (既定 500)"}}}})~",
    R"~({"name":"excubitor_ports","description":"ポート占有・衝突レポート (catalog 宣言 port の重複、 LISTEN 占有、 foreign 衝突)。","inputSchema":{}})~",
    R"~({"name":"excubitor_error_tasks","description":"エラー triage キュー (検知済みエラー)。 state で絞り込み (open/ack/resolved/dismissed/snoozed)。","inputSchema":{"properties":{"state":{"type":"string","description":"絞り込む state"}}}})~",
    R"~({"name":"excubitor_control_service","description":"サービスを start / stop / restart する (再起動含む)。 docker-compose / node / dev-process-md / app に対応。","inputSchema":{"properties":{"code":{"type":"string","description":"サービスコード"},"action":{"type":"string","enum":["start","stop","restart"],"description":"操作 (restart で再起動)"}},"required":["code","action"]}})~",
    R"~({"name":"excubitor_update_service","description":"サービスのリポを pull (更新) する。 git ff-only → 任意で npm install / build → 起動中なら restart。 dirty なリポは中断。","inputSchema":{"properties":{"code":{"type":"string","description":"サービスコード"},"install":{"type":"boolean","description":"package.json があれば npm install する (既定 true)"},"restart":{"type":"boolean","description":"起動中なら適用後に restart する (既定 true)。 pull のみなら false"}},"required":["code"]}})~",
    R"~({"name":"excubitor_check_updates","description":"全サービスのアップデート状態 (ブランチ / behind / ahead / dirty)。 fetch=true で origin を取得 (遅い)。","inputSchema":{"properties":{"fetch":{"type":"boolean","description":"origin を fetch してから比較する"}}}})~",
    R"~({"name":"excubitor_branch_status","description":"単一サービスのブランチ状況 (現在ブランチ / ローカル+リモート一覧 / ahead-behind / dirty)。","inputSchema":{"properties":{"code":{"type":"string","description":"サービスコード"}},"required":["code"]}})~",
    R"~({"name":"excubitor_memory_summary","description":"メモリ + CPU 監視サマリ。 各サービス / WSL / マシン全体 (host) の RSS・CPU%・リーク判定。","inputSchema":{}})~",
    R"~({"name":"excubitor_federation_services","description":"他拠点 (リモート Excubitor ピア) を含む全ノードのサービス集約。 local + 各 enabled ピアのサマリ/サービス/host メトリクス (ピア分は巡回キャッシュ)。","inputSchema":{}})~",
    R"~({"name":"excubitor_federation_mesh","description":"拠点メッシュの集約。 拠点ごとの到達性、 拠点→拠点のつながり (双方向別々)、 サービスごとにどの拠点が担保しているか (duplicate_managed / uncovered / down の指摘付き)。 値は各拠点がキャッシュした死活で、 呼んでも probe は走らない。","inputSchema":{}})~",
    R"~({"name":"excubitor_request_operation","description":"拠点の Excubitor に依頼する: update (最新の取得だけ) / restart / deploy (取得+install+build+再起動) / reflect (build+版ズレ時だけ再起動) / start / stop。 target は サービスコード か \"excubitor\" (その拠点の Excubitor 自身。 start/stop 不可)。 peer_id を省くと自拠点への依頼。 依頼は非同期で、 返る operation.id を excubitor_operation_status で追う。 他拠点への依頼は相互登録済みのピアにだけ届く。","inputSchema":{"properties":{"peer_id":{"type":"string","description":"ピア ID (excubitor_list_peers で取得)。 省略時は自拠点"},"target":{"type":"string","description":"サービスコード、 または \"excubitor\""},"action":{"type":"string","enum":["update","restart","deploy","reflect","start","stop","stash"],"description":"stash は未コミット変更と未追跡ファイルを Git stash に退避する明示操作。退避後の deploy は別操作。"}},"required":["target","action"]}})~",
    R"~({"name":"excubitor_operation_status","description":"依頼の状態 (queued / running / restarting / succeeded / failed) と実行した手順。 peer_id を省くと自拠点の依頼。","inputSchema":{"properties":{"operation_id":{"type":"string","description":"excubitor_request_operation が返した operation.id"},"peer_id":{"type":"string","description":"依頼先のピア ID。 省略時は自拠点"}},"required":["operation_id"]}})~",
    R"~({"name":"excubitor_cf_tunnel_routes","description":"Cloudflare Tunnel の public hostname ルートを list / add / remove する (CF トークンは Excubitor が保持)。変更は allowlist 掲載 hostname のみ。remove は remove_dns / remove_access で tunnel 向き CNAME と Access アプリも消せる (Tunnel 自体の削除は WebUI のみ)。","inputSchema":{"properties":{"action":{"type":"string","enum":["list","add","remove"],"description":"操作"},"tunnel":{"type":"string","description":"tunnel の id か name (アカウントに 1 本だけなら省略可)"},"hostname":{"type":"string","description":"add / remove 対象の hostname (add/remove で必須)"},"service":{"type":"string","description":"add の転送先 (例 http://127.0.0.1:17400)"},"path":{"type":"string","description":"パス条件 (CF ingress の path 正規表現)"},"remove_dns":{"type":"boolean","description":"remove 時、hostname の tunnel 向き CNAME も消す"},"remove_access":{"type":"boolean","description":"remove 時、hostname の Access アプリも消す"},"access_service":{"type":"string","description":"remove_access 時、runtime-config から cloudflareAccess を外すサービスコード"}},"required":["action"]}})~",
    R"~({"name":"excubitor_list_peers","description":"登録済みの他拠点 Excubitor ピア一覧 (name / base_url / 疎通状態)。","inputSchema":{}})~",
};

Json read_definitions() {
    constexpr const char* draft = "http://json-schema.org/draft-07/schema#";
    Json all = Json::array();
    for (const char* text : kTools) {
        Json tool = lapilli::json::parse(text);
        Json schema = Json::object();
        const Json written = std::move(tool["inputSchema"]);
        if (written.empty()) {
            schema["$schema"] = draft;
            schema["type"] = "object";
            schema["properties"] = Json::object();
        } else {
            schema["type"] = "object";
            for (const auto& [key, value] : written.items()) schema[key] = value;
            schema["additionalProperties"] = false;
            schema["$schema"] = draft;
        }
        tool["inputSchema"] = std::move(schema);
        tool["execution"] = Json::object();
        tool["execution"]["taskSupport"] = "forbidden";
        all.push_back(std::move(tool));
    }
    return all;
}

} // namespace

const Json& tool_definitions() {
    static const Json all = read_definitions();
    return all;
}

} // namespace excubitor::mcp
