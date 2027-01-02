// Domain: http-api
#pragma once
#include <charconv>
#include "common/env.hpp"
#include "backend/backup_preview.hpp"
#include <lapilli/url.hpp>
#include <lapilli/text.hpp>
#include "backend/native_local.hpp"

namespace excubitor::backend::ui {
inline std::string escape(std::string_view text) {
    std::string out;
    for (char c:text) switch (c) {
        case '&':out+="&amp;";break;
        case '<':out+="&lt;";break;
        case '>':out+="&gt;";break;
        case '"':out+="&quot;";break;
        case 39:out+="&#39;";break;
        default:out+=c;
    }
    return out;
}
inline bool identifier(std::string_view code) {
    return !code.empty() && code.size()<=128 && code!="." && code!=".." &&
        code.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-")==code.npos;
}
inline LocalResponse page(int status,const std::string& content) {
    return {status,"text/html; charset=utf-8",R"HTML(<!doctype html><html lang="ja"><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1"><title>Excubitor</title>
<style>
body{margin:0;background:#f1f5f5;color:#173638;font:16px/1.65 system-ui,sans-serif}
nav,main{max-width:1100px;margin:auto;padding:1.4rem}header{background:#163e41;color:white}
nav{display:flex;align-items:center;gap:1.2rem;flex-wrap:wrap}input,select{font:inherit;border:1px solid #95b6b5;border-radius:.45rem;padding:.45rem}nav strong{margin-right:auto;font-size:1.35rem}
nav a{color:white}a{color:#00675e;text-underline-offset:4px}
article,details{background:white;border:1px solid #c8dcdb;border-radius:14px;padding:1rem;margin:1rem 0;overflow-wrap:anywhere}
h1,h2{line-height:1.3}summary{cursor:pointer;font-weight:bold}form{display:inline}
button{font:inherit;margin:.45rem .35rem .45rem 0;border:0;border-radius:.5rem;padding:.45rem 1.15rem;background:#00675e;color:white;cursor:pointer}
button.stop{background:#913830}button:disabled{opacity:.55}code,small{color:#45686b}
[role=alert]{color:#922c27}pre{white-space:pre-wrap;overflow-wrap:anywhere}
</style><header><nav><strong>Excubitor</strong><a href="/">サービス</a>
<a href="/ui/ports">ポート</a><a href="/ui/memory">メモリ</a>
<a href="/ui/compute">AWS 計算</a><a href="/ui/colab">Colab 拠点</a>
 )HTML"
#ifdef __linux__
+ std::string(env::get("EXCUBITOR_SETTINGS")=="1"?"<a href='/ui/vault'>Vault</a>":"")
#else
+ std::string()
#endif
+ R"HTML(<a href="/ui/daily">日次更新設定</a><a href="/ui/releases">リリース</a></nav></header><main>)HTML"+content+"</main></html>"};
}
inline std::string form(const std::string& url,const std::string& label,bool disabled=false) {
    return "<form method=post action=\""+escape(url)+"\"><button type=submit"+
        (label=="停止" ? " class=stop":"")+(disabled?" disabled":"")+">"+label+"</button></form>";
}
inline std::string text(const Json& j,const char* k) { return escape(j.at(k).get<std::string>()); }
struct Search {
    std::string query;
    std::string filter="all";
    bool matches(const Json& site,const Json& service) const {
        const auto value=service.at("name").get<std::string>()+" "+service.at("code").get<std::string>();
        if (lapilli::text::ascii_lower(value).find(lapilli::text::ascii_lower(query))==std::string::npos)
            return false;
        if (filter=="startup") return service.at("startup")==true;
        if (filter=="attention") return service.at("state")!="up" || site.at("stale")==true ||
                                           site.at("connected")!=true;
        return filter=="all";
    }
    std::string toolbar() const {
        std::string out="<form method=get action='/ui/search'><label>検索 <input type=search name=q "
            "maxlength=128 placeholder='サービス名・コード' value='"+escape(query)+"'></label> "
            "<label>表示 <select name=filter>";
        for (const auto& [id,label]:std::map<std::string,std::string>{{"all","すべて"},
             {"startup","スタートアップ"},{"attention","要確認"}})
            out+="<option value='"+id+"'"+(filter==id?" selected":"")+">"+label+"</option>";
        return out+"</select></label> <button>検索</button> <a href='/'>解除</a></form>";
    }
};
inline std::optional<Search> parse_search(std::string_view target) {
    if (target=="/ui/search") return Search{};
    if (!target.starts_with("/ui/search?") || target.size()>2048) return {};
    target.remove_prefix(11);
    if (!lapilli::url::decode_uri_component(target)) return {};
    Search result;
    bool seen_filter=false,seen_query=false;
    for (const auto& [key,value]:lapilli::url::parse_query(target)) {
        if (key=="q" && !seen_query) {
            if (lapilli::text::js_length(value)>128 || value.find_first_of("\r\n\0",0,3)!=value.npos) return {};
            result.query=value;
            seen_query=true;
        } else if (key=="filter" && !seen_filter &&
                  (value=="all" || value=="startup" || value=="attention")) {
            result.filter=value;
            seen_filter=true;
        } else return {};
    }
    return result;
}

inline std::optional<std::string> schedule_json(std::string_view form) {
    if (form.empty() || form.size()>1024 || form.front()=='?' ||
        !lapilli::url::decode_uri_component(form)) return {};
    Json settings=Json::object();
    for (const auto& [k,v]:lapilli::url::parse_query(form)) {
        if (settings.contains(k) || v.empty() || v.find_first_of("\r\n\0",0,3)!=v.npos) return {};
        if (k=="enabled" && (v=="0" || v=="1")) settings[k]=v=="1";
        else if (k=="time" || k=="timezone") settings[k]=v;
        else return {};
    }
    if (settings.size()!=3) return {};
    return lapilli::json::stringify(settings);
}

inline std::string daily_view(const Json& data,bool writable=false) {
    const auto& settings=data.at("settings");
    std::string out="<h1>日次更新設定</h1>";
    if (!writable) out+="<p>閲覧専用</p>";
    else {
        const bool on=settings.at("enabled").get<bool>();
        out+="<form method=post action='/ui/daily/save'><label>自動更新 <select name=enabled>";
        out+=on?"<option value=1 selected>有効</option><option value=0>無効</option>":
                "<option value=0 selected>無効</option><option value=1>有効</option>";
        out+="</select></label> <label>時刻 <input required type=time name=time value='"+
             text(settings,"time")+"'></label> <label>時間帯 <input required name=timezone value='"+
             text(settings,"timezone")+"'></label><button>設定を保存</button></form>";
    }
    out+="<article>";
    out+=settings.at("enabled").get<bool>()?"有効":"無効";
    out+=" · "+text(settings,"time")+" · "+text(settings,"timezone")+"</article><h2>更新履歴</h2>";
    const auto& runs=data.at("runs").get_ref<const Json::array_t&>();
    if (runs.empty()) out+="<p>履歴はありません。</p>";
    for (const auto& run:runs) {
        out+="<article>"+text(run,"day")+" · "+text(run,"status");
        if (run.at("recoveryPending").get<bool>()) out+=" · 復旧待ち";
        out+="</article>";
    }
    return out;
}
inline std::string overview(const Json& data,const Search& search={}) {
    std::string html="<h1>サービス一覧</h1><a href='/'>状態を更新</a>";
    html+=search.toolbar();
    for (const auto& site:data.at("sites")) {
        html+="<h2>"+text(site,"name")+"</h2>";
        if (site.at("stale")==true) html+="<p role=alert>最終観測から時間が経過しています。</p>";
        bool visible=false;
        for (const auto& service:site.at("services")) {
            if (!search.matches(site,service)) continue;
            visible=true;
            html+="<details><summary>"+text(service,"name")+" · "+text(service,"state")+"</summary>";
            for (const auto& c:service.at("components")) {
                const auto id=c.at("code").get<std::string>();
                html+="<article><strong>"+text(c,"name")+"</strong> · <code>"+escape(id)+"</code> · "+
                     (c.at("observed")==true?text(c,"state"):"未観測")+" · "+
                     (c.at("version").is_string()?text(c,"version"):"バージョン未報告")+"<br>";
                if (site.at("local")==true && identifier(id)) {
                    const auto base="/ui/service/"+id+"/";
                    html+="<a href='/ui/logs/"+id+"'>ログ</a> ";
                    const bool disabled=c.at("disabled")==true;
                    html+=form(base+"start","起動",disabled)+form(base+"restart","再起動",disabled)+form(base+"stop","停止");
                }
                html+="</article>";
            }
            html+="</details>";
        }
        if (!visible) html+=site.at("services").empty()?"<p>サービス情報はまだ取得できていません。</p>":
            "<p>条件に一致するサービスがありません。</p>";
    }
    return html;
}
inline std::string colab(const Json& data) {
    std::string html="<h1>Colab 拠点</h1><a href='/ui/colab'>状態を更新</a><article>";
    html+=data.at("enabled")!=true?"無効":data.at("ready")==true?"接続確認済み":"接続未確認";
    const auto& job=data.at("job");
    if (job.is_null()) html+="<p>実行中のジョブはありません。</p>";
    else {
        const auto id=job.at("id").get<std::string>();
        html+="<p>"+text(job,"programId")+" · "+text(job,"gpu")+" · "+
             (job.at("phase")=="accepted"?"受付済み":text(job,"phase"))+"</p>";
        html+="<p>実行期限 (Unix ms) "+std::to_string(job.at("deadlineAt").get<long long>())+"</p>";
        if (!job.at("stopReason").is_null()) html+="<p>停止要求済み</p>";
        if (identifier(id)) html+=form("/ui/colab/"+id+"/cancel","停止",!job.at("stopReason").is_null());
    }
    return html+"</article>";
}

// An owner may supply its own validated writer. Never infer ownership from
// the HTTP listener, the path to a database or supervisor environment flags.
using ScheduleWriter=std::function<LocalResponse(std::string_view)>;
using LogReader=std::function<std::optional<Json>(const std::string&)>;
inline bool receipt_id(std::string_view id) {
    return !id.empty() && id.size()<=64 && id.find_first_not_of("0123456789abcdef-")==id.npos;
}
struct JobPage {
    bool active=false;
    unsigned offset=0;

    std::string query(unsigned start) const {
        std::string q=active?"?active=true":"";
        if (start) q+=(active?"&offset=":"?offset=")+std::to_string(start);
        return q;
    }
};

inline std::optional<JobPage> job_page(std::string_view target) {
    if (!target.starts_with("/ui/compute")) return std::nullopt;
    target.remove_prefix(11);
    JobPage page;
    page.active=target.starts_with("?active=true");
    if (page.active) target.remove_prefix(12);
    if (target.empty()) return page;
    if (!target.starts_with(page.active?"&offset=":"?offset=")) return std::nullopt;
    target.remove_prefix(8);
    if (target.empty() || target.front()=='0') return std::nullopt;
    const auto end=target.data()+target.size();
    const auto [ptr,ec]=std::from_chars(target.data(),end,page.offset);
    if (ec!=std::errc{} || ptr!=end || page.offset>1000000 || page.offset%50) return std::nullopt;
    return page;
}

inline std::string job_summary(const Json& row) {
    auto id=row.at("operation_id").get<std::string>();
    const auto name=text(row,"job_id");
    const auto link=receipt_id(id)?"<a href='/ui/compute/"+id+"'>"+name+"</a>":name;
    return "<article>"+link+" · "+
        text(row,"submission")+" · "+text(row,"release")+"<br><small>"+text(row,"created_at")+"</small></article>";
}
using CheckBackup=std::function<std::optional<backup_selection::Inspection>(std::string_view)>;
inline void attach(RelayOptions& options,ScheduleWriter save={},LogReader reader={},CheckBackup check_backup={}) {
    if (options.access_guard || options.host!="127.0.0.1") return;
    options.local=[api=std::move(options.local),control=options.isolated_control,monitor=options.monitor_read,save=std::move(save),reader=std::move(reader),check_backup=std::move(check_backup)]
        (const LocalRequest& r)->std::optional<LocalResponse> {
        if (r.path=="/ui/daily/save" && r.method=="POST") {
            // Only the exact urlencoded form transport populates daily_body on POST.
            if (!save || !r.verified_loopback || r.proxied || r.ambiguous || r.target!=r.path ||
                !r.host || !r.origin || *r.origin!="http://"+*r.host || r.fetch_site!="same-origin" ||
                !r.has_body || r.json_media || r.daily_body.empty()) return local_error(403,"denied");
            auto write=r;
            write.target=write.path="/api/v1/daily-update";
            write.method="PUT";
            write.json_media=true;
            if (auto error=browser_rejection(browser_gate(write,false))) return error;
            auto payload=schedule_json(r.daily_body);
            if (!payload) return local_error(400,"invalid_settings");
            auto result=save(*payload);
            std::string message=result.status==200?"<p role=status>設定を保存しました。</p>":
                result.status==409?"<p role=alert>復旧待ちのため有効にできません。</p>":
                "<p role=alert>設定を保存できません。</p>";
            return page(result.status,message+"<a href='/ui/daily'>設定を再読込</a>");
        }
        if (r.path!="/" && r.path!="/index.html" && !r.path.starts_with("/ui/")) return api(r);
        const auto jobs=r.path=="/ui/compute"?job_page(r.target):std::nullopt;
        if (!r.verified_loopback || r.ambiguous || r.proxied ||
            (r.path!=r.target && !((jobs || r.path=="/ui/search" || (reader && !monitor && r.path.starts_with("/ui/logs/"))) && (r.method=="GET" || r.method=="HEAD"))) ||
            r.has_body || browser_gate(r,false)!=BrowserGate::local) return local_error(403,"denied");
        try {
            if (r.method=="POST") {
                if (!r.origin || !r.host || *r.origin!="http://"+*r.host || r.fetch_site!="same-origin")
                    return local_error(403,"denied");
                auto req=r;
                if (r.path.starts_with("/ui/service/") && control) {
                    const auto pos=r.path.rfind('/');
                    const auto id=r.path.substr(12,pos-12),action=r.path.substr(pos+1);
                    if (pos<=12 || !identifier(id) || (action!="start" && action!="restart" && action!="stop"))
                        return local_error(400,"invalid_action");
                    req.target=req.path="/api/v1/services/"+id+"/control";
                    const auto body=lapilli::json::stringify(Json{{"action",action}});
                    req.json_media=true;
                    req.has_body=true;
                    const auto result=control(req,body,std::nullopt);
                    if (result.status==200 && lapilli::json::parse(result.body).at("ok")==true)
                        return page(200,"<p role=status>操作を受け付けました。</p><a href='/'>一覧に戻る</a>");
                    return page(result.status==200?503:result.status,"<p role=alert>操作に失敗しました。</p><a href='/'>一覧に戻る</a>");
                }
                if (r.path.starts_with("/ui/colab/") && r.path.ends_with("/cancel") && r.path.size()>17) {
                    const auto id=r.path.substr(10,r.path.size()-17);
                    if (!identifier(id)) return local_error(400,"invalid_job");
                    req.target=req.path="/api/v1/colab/site/jobs/"+id+"/cancel";
                    const auto result=api(req);
                    if (result && result->status==200)
                        return page(200,"<p role=status>停止要求済み</p><a href='/ui/colab'>状態を更新</a>");
                    return page(result?result->status:501,"<p role=alert>停止要求に失敗しました。</p><a href='/ui/colab'>状態を更新</a>");
                }
                return local_error(404,"not_found");
            }
            if (r.method!="GET" && r.method!="HEAD") return local_error(405,"method_not_allowed");
            if (check_backup && (r.path=="/ui/pg-backup" || r.path.starts_with("/ui/pg-backup/"))) {
                std::string html="<h1>バックアップの事前検査</h1>"
                    "<p>最新の完了世代を読み取り、サイズ、SHA-256、保存形式と行数台帳の書式を検査します。"
                    "暗号タグの検証、復号、復元、実際の行数照合は行いません。</p>"
                    "<article><a href='/ui/pg-backup/drill'>訓練対象の両DB</a> · "
                    "<a href='/ui/pg-backup/concordia'>復元対象 concordia</a> · "
                    "<a href='/ui/pg-backup/revisor'>復元対象 revisor</a></article>"
                    "<p><a href='/ui/pg-backup/expiry'>保存期限を確認</a>（世代の日時のみ。削除は行いません）</p>";
                if (r.path=="/ui/pg-backup") return page(200,html);
                auto target=r.path.substr(std::string_view("/ui/pg-backup/").size());
                if (target=="expiry") {
                    auto report=check_backup(target);
                    const auto* view=report?std::get_if<backup_selection::Expiry>(&*report):nullptr;
                    if (!view) return page(503,html+"<p role=alert>保存期限を確認できません。</p>");
                    html+="<article role=status>保存期間 "+std::to_string(view->days)+"日 · 全"+
                          std::to_string(view->total)+"世代 · 期限到達 "+
                          std::to_string(view->candidates.size())+"世代</article>"
                          "<p>失敗・未完了を含む世代の作成日時（UTC）</p><ul>";
                    for (const auto& stamp:view->candidates) html+="<li>"+escape(stamp)+"</li>";
                    return page(200,html+"</ul>");
                }
                if (target!="drill" && target!="concordia" && target!="revisor")
                    return local_error(404,"not_found");
                auto report=check_backup(target);
                const auto* result=report?std::get_if<backup_selection::Selection>(&*report):nullptr;
                if (!result || result->outcome!=backup_selection::Outcome::selected)
                    return page(503,html+"<p role=alert>ファイルの整合性を確認できません。</p>");
                html+="<article role=status>ファイル照合済み · "+escape(result->stamp);
                for (const auto& db:result->databases) html+=" · "+escape(db);
                return page(200,html+"</article>");
            }
            if (r.path.starts_with("/ui/logs/")) {
                const auto id=r.path.substr(9);
                if (!identifier(id)) return local_error(400,"invalid_service");
                if (reader && !monitor) {
                    std::size_t remaining=200;
                    if (r.path!=r.target) {
                        const auto prefix=r.path+"?limit=";
                        if (!r.target.starts_with(prefix)) return local_error(400,"invalid_limit");
                        const auto digits=std::string_view(r.target).substr(prefix.size());
                        auto [ptr,ec]=std::from_chars(digits.data(),digits.data()+digits.size(),remaining);
                        if (ec!=std::errc{} || ptr!=digits.data()+digits.size()) return local_error(400,"invalid_limit");
                        remaining=std::clamp<std::size_t>(remaining,1,2000);
                    }
                    auto snapshot=reader(id);
                    if (!snapshot) return page(503,"<p role=alert>ログを取得できません。</p>");
                    std::string html="<h1>"+escape(id)+" のプロセスログ</h1>"
                        "<p>許可済みの定型行のみ。各出力内で新しい順に直近1 MiBを確認します。</p>";
                    html+="<a href='/ui/logs/"+id+"?limit=2000'>最大2,000行を表示</a>";
                    const auto& errors=snapshot->at("stderr");
                    const auto reserved=std::min(errors.size(),remaining/2);
                    for (auto channel:{"stdout","stderr"}) {
                        html+="<h2>"+std::string(channel)+"</h2>";
                        const auto& rows=snapshot->at(channel);
                        if (rows.empty()) html+="<p>表示できる定型行はありません。</p>";
                        for (const auto& line:rows) {
                            if (remaining==(std::string_view(channel)=="stdout"?reserved:0)) {html+="<p>表示上限に達しました。</p>"; break;}
                            html+="<pre>"+escape(line.get<std::string>())+"</pre>";
                            --remaining;
                        }
                    }
                    return page(200,html);
                }
                auto req=r;
                req.method="GET";
                req.target=req.path="/api/v1/services/"+id+"/logs/recent";
                const auto result=monitor?monitor(req):std::nullopt;
                if (!result || result->status!=200)
                    return page(result?result->status:503,"<p role=alert>ログを取得できません。</p>");
                const auto data=lapilli::json::parse(result->body);
                const auto& rows=data.at("logs").get_ref<const Json::array_t&>();
                std::string out="<h1>"+escape(id)+" のログ</h1>";
                if (rows.empty()) out+="<p>ログはありません。</p>";
                for (const auto& row:rows) {
                    if (row.at("code")!=id) return local_error(503,"logs_unavailable");
                    out+="<article>"+std::to_string(row.at("ts").get<std::int64_t>())+
                         " · "+text(row,"channel")+"<pre>"+text(row,"line")+"</pre></article>";
                }
                return page(200,out);
            }
            if (r.path=="/ui/releases/discutere-allinone") {
                auto req=r;
                req.method="GET";
                req.target=req.path="/api/v1/releases/discutere-allinone";
                const auto result=api(req);
                if (!result || result->status!=200)
                    return page(result?result->status:503,"<p role=alert>配置計画を取得できません。</p>");
                const auto detail=lapilli::json::parse(result->body);
                const auto& plan=detail.at("plan");
                const auto& parts=plan.at("components");
                const bool metadata=!parts.empty() && parts.at(0).contains("git");
                std::string html="<h1>配置計画</h1><p>";
                html+=metadata?"リポジトリの配置先は未確認です。":"リポジトリと Git は未確認です。";
                html+="ビルドの可否は判定していません。</p>";
                for (const auto& row:parts) {
                    html+="<article>"+text(row,"code")+" · "+text(row,"role")+" → "+text(row,"bundleSubdir");
                    if (metadata) {
                        const auto& git=row.at("git");
                        html+="<br>Git "+text(git,"branch")+" · "+text(git,"commit")+
                              (git.at("dirty").get<bool>()?" · 未コミットの変更あり":" · 変更なし");
                    }
                    html+="</article>";
                }
                html+="<h2>ビルド順</h2><ol>";
                for (const auto& code:plan.at("buildOrder"))
                    html+="<li>"+escape(code.get<std::string>())+"</li>";
                return page(200,html+"</ol><a href='/ui/releases'>一覧に戻る</a>");
            }
            if (r.path.starts_with("/ui/compute/")) {
                const auto id=r.path.substr(12);
                if (!receipt_id(id)) return local_error(404,"job_not_found");
                auto req=r;
                req.method="GET";
                req.target=req.path="/api/v1/aws-compute/jobs/"+id;
                const auto result=api(req);
                if (!result || result->status!=200)
                    return page(result?result->status:503,"<p role=alert>ジョブを取得できません。</p>");
                const auto job=lapilli::json::parse(result->body);
                if (job.at("operation_id")!=id) return local_error(503,"job_unavailable");
                const auto observed=[&](const char* field) {
                    return (!job.contains(field) || job.at(field).is_null())?std::string("記録なし"):text(job,field);
                };
                return page(200,"<h1>ジョブ詳細</h1>"+job_summary(job)+
                    "<article>対象 "+text(job,"target_id")+" · "+text(job,"kind")+
                    "<br>期限 "+text(job,"deadline")+
                    "<br>観測状態 "+observed("provider_state")+"<br>観測時刻 "+observed("observed_at")+
                    "<br>解放時刻 "+observed("released_at")+"</article><a href='/ui/compute'>一覧に戻る</a>");
            }
            const std::map<std::string,std::string> pages{
                {"/ui/search","overview"},{"/ui/daily","daily-update"},{"/","overview"},{"/index.html","overview"},{"/ui/colab","colab/site"},
                {"/ui/memory","memory/summary"},{"/ui/ports","ports"},
                {"/ui/compute","aws-compute/jobs"},{"/ui/releases","releases"}};
            if (!pages.contains(r.path)) return local_error(404,"not_found");
            auto search=r.path=="/ui/search"?parse_search(r.target):std::optional<Search>{Search{}};
            if (!search) return local_error(400,"invalid_search");
            auto req=r;
            req.method="GET";
            req.target=req.path="/api/v1/"+pages.at(r.path);
            if (jobs) {
                req.target+=jobs->query(jobs->offset);
                req.target+=req.target==req.path?"?limit=51":"&limit=51";
            }
            const auto result=api(req);
            if (!result || result->status!=200)
                return page(result?result->status:501,"<p role=alert>状態を取得できません。</p>");
            auto data=lapilli::json::parse(result->body);
            if (pages.at(r.path)=="overview") {
                auto html=overview(data,*search);
                if (check_backup && r.path=="/") html+="<p><a href='/ui/pg-backup'>バックアップの事前検査</a></p>";
                return page(200,html);
            }
            if (r.path=="/ui/compute") {
                if (!jobs) return local_error(400,"invalid_page");
                std::string index=jobs->active
                    ? "<h1>AWS 計算 · 未解放</h1><a href='/ui/compute'>絞り込みを解除</a>"
                    : "<h1>AWS 計算</h1><a href='/ui/compute?active=true'>未解放のみ表示</a>";
                auto& rows=data.at("jobs").get_ref<Json::array_t&>();
                const bool more=rows.size()==51;
                if (more) rows.pop_back();
                for (const auto& row:rows) index+=job_summary(row);
                if (rows.empty()) index+="<p>ジョブはありません。</p>";
                const auto link=[&](unsigned offset,const char* rel,const char* label) {
                    return "<a href='/ui/compute"+escape(jobs->query(offset))+"' rel='"+rel+"'>"+label+"</a>";
                };
                if (jobs->offset) index+=link(jobs->offset-50,"prev","前のページ");
                if (more && jobs->offset<1000000) index+=link(jobs->offset+50,"next","次のページ");
                // Preserve the existing receipt projection on the list screen.
                return page(200,index+"<details><summary>台帳の詳細</summary><pre>"+
                            escape(data.dump(2))+"</pre></details>");
            }
            if (r.path=="/ui/releases" && data.at("releases").size()==1 &&
                data.at("releases").at(0).at("name")=="discutere-allinone")
                return page(200,"<h1>リリース</h1><article><a href='/ui/releases/discutere-allinone'>配置計画を見る</a><pre>"+
                            escape(data.dump(2))+"</pre></article>");
            if (r.path=="/ui/daily") return page(200,daily_view(data,static_cast<bool>(save)));
            if (r.path=="/ui/colab") return page(200,colab(data));
            return page(200,"<h1>"+escape(pages.at(r.path))+"</h1><article><pre>"+
                        escape(data.dump(2))+"</pre></article>");
        } catch (...) { return page(503,"<p role=alert>状態を取得できません。</p>"); }
    };
}
} // namespace excubitor::backend::ui
