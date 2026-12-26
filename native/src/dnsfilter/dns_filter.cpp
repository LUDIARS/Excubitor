// Domain: dns-filter
#include "dnsfilter/dns_filter.hpp"

#include <stdexcept>

namespace excubitor::dnsfilter {
namespace {

using lapilli::Json;

constexpr std::chrono::seconds kReconcileEvery{5};
constexpr std::size_t kFirstLogSize = 500;

netwatch::EntryFileFormat rule_format() {
    netwatch::EntryFileFormat format;
    format.format = "excubitor-dns-filter-rules";
    format.list_key = "rules";
    format.value_key = "domain";
    format.may_stay = true;
    format.file_name = "規則ファイル";
    format.duplicate = "同じドメインの規則が期限内にある";
    format.subject = "規則は";
    format.missing = "その規則は無い";
    return format;
}

netwatch::EntryChange refused(int status, std::string error) { return {std::nullopt, status, std::move(error), std::nullopt}; }

} // namespace

DnsFilter::DnsFilter(DnsFilterOptions options)
    : options_(std::move(options)),
      entries_(rule_format(), options_.entries),
      log_(kFirstLogSize),
      task_({[this] { reconcile(); }, [] { return kReconcileEvery; },
             [this](const std::string& error) { options_.log(40, "dns-filter: reconcile failed", Json{{"err", error}}); }}) {}

DnsFilter::~DnsFilter() { stop(); }

void DnsFilter::start() { task_.start(); }

void DnsFilter::stop() {
    task_.stop();
    std::shared_ptr<Server> closing;
    std::lock_guard lock(mutex_);
    closing.swap(server_);
    state_ = "off";
}

void DnsFilter::reconcile() {
    Settings settings;
    try {
        settings = resolve_settings(options_.catalog(), *options_.env, options_.root);
    } catch (const std::exception& error) {
        const std::string message = std::string("設定が不正: ") + error.what();
        std::lock_guard lock(mutex_);
        if (state_ == "running") {
            config_error_ = message;
            return;
        }
        rule_settings_.reset();
        book_revision_.reset();
        disabled_reason_ = message;
        state_ = "failed";
        reason_ = message;
        return;
    }
    // Read before the settings count: nothing is added to a file that was not read yet.
    if (settings.rules) entries_.use(settings.rules->file);
    {
        std::lock_guard lock(mutex_);
        config_error_.reset();
        rule_settings_ = settings.rules;
        book_revision_.reset();
        disabled_reason_ = settings.disabled_reason;
    }
    if (settings.rules) {
        try {
            entries_.expire();
        } catch (const std::exception& error) {
            options_.log(40, "dns-filter: expiry write failed", Json{{"err", error.what()}});
        }
    }
    std::shared_ptr<Server> closing;
    {
        std::lock_guard lock(mutex_);
        if (settings.server) log_.resize(settings.server->query_log_size);
        if (settings.server && server_ && server_settings_->same_server(*settings.server)) return;
        closing.swap(server_);
        server_settings_ = settings.server;
        state_ = settings.server ? "starting" : "off";
        reason_ = settings.server ? std::nullopt : std::optional(settings.disabled_reason);
    }
    closing.reset();
    if (settings.server) open_server(*settings.server);
}

void DnsFilter::open_server(const ServerSettings& settings) {
    ServerDeps deps;
    deps.decide = [this](const std::string& name) { return decide(name); };
    deps.record = [this](QueryRecord record) {
        std::lock_guard lock(mutex_);
        log_.add(std::move(record));
    };
    deps.count = [this](bool malformed) {
        std::lock_guard lock(mutex_);
        ++log_.counters.total;
        ++(malformed ? log_.counters.malformed : log_.counters.refused);
    };
    deps.on_answer = options_.on_answer;
    deps.now_ms = options_.entries.now_ms;
    deps.log = options_.log;
    auto server = std::make_shared<Server>(settings, std::move(deps));
    std::string failure;
    try {
        server->start();
    } catch (const std::exception& error) {
        failure = error.what();
    }
    Json listen = Json::array();
    for (const auto& endpoint : settings.listen) listen.push_back(endpoint.text());
    if (failure.empty()) options_.log(30, "dns-filter: listening", Json{{"listen", listen}, {"upstream", settings.upstream.text()}});
    else options_.log(40, "dns-filter: listen failed", Json{{"err", failure}});
    std::lock_guard lock(mutex_);
    // Without a server the next reconcile tries again: the port may be free by then.
    if (failure.empty()) server_ = std::move(server);
    state_ = failure.empty() ? "running" : "failed";
    if (!failure.empty()) reason_ = failure;
}

Decision DnsFilter::decide(const std::string& name) {
    std::lock_guard lock(mutex_);
    const long long revision = entries_.revision();
    if (book_revision_ != revision) {
        std::vector<std::string> domains;
        for (auto& entry : entries_.list()) domains.push_back(std::move(entry.value));
        book_ = rule_settings_ ? RuleBook{rule_settings_->allowed, DomainSet(std::move(domains)), rule_settings_->blocked, rule_settings_->doh} : RuleBook{};
        book_revision_ = revision;
    }
    return dnsfilter::decide(name, book_);
}

DnsFilterStatus DnsFilter::status() const {
    std::lock_guard lock(mutex_);
    DnsFilterStatus out;
    out.state = state_;
    out.reason = reason_;
    out.config_error = config_error_;
    if (server_settings_) {
        for (const auto& endpoint : server_settings_->listen) out.listen.push_back(endpoint.text());
        out.upstream = server_settings_->upstream.text();
    }
    out.counters = log_.counters;
    out.in_flight = server_ ? server_->in_flight() : 0;
    out.api_rules = entries_.list().size();
    if (rule_settings_) {
        out.config_rules = rule_settings_->blocked.size();
        out.doh_rules = rule_settings_->doh.size();
        out.allowed_rules = rule_settings_->allowed.size();
    }
    return out;
}

std::vector<QueryRecord> DnsFilter::queries(std::size_t limit, const std::function<bool(const QueryRecord&)>& wanted) const {
    std::lock_guard lock(mutex_);
    return log_.recent(limit, wanted);
}

std::optional<std::string> DnsFilter::not_ready() const {
    {
        std::lock_guard lock(mutex_);
        if (!rule_settings_) return disabled_reason_;
    }
    return entries_.failure();
}

DnsFilter::Rules DnsFilter::rules() const {
    Rules out;
    out.reason = not_ready();
    {
        std::lock_guard lock(mutex_);
        out.state = !rule_settings_ ? "disabled" : out.reason ? "failed" : "ok";
    }
    out.rules = entries_.list();
    return out;
}

netwatch::EntryChange DnsFilter::add_rule(const std::string& domain, const std::string& reason, std::optional<double> ttl_minutes, const std::string& actor) {
    if (const auto why = not_ready()) return refused(503, *why);
    std::size_t most = 0;
    std::optional<std::string> allowed_by;
    const DomainRead read = read_domain(domain);
    {
        std::lock_guard lock(mutex_);
        if (!rule_settings_) return refused(503, disabled_reason_);
        if (ttl_minutes && (*ttl_minutes <= 0 || *ttl_minutes * 60000 > static_cast<double>(rule_settings_->max_ttl_ms))) {
            return refused(400, "ttl_minutes は 1〜" + std::to_string(rule_settings_->max_ttl_ms / 60000) + " の整数 (省略で期限なし)");
        }
        if (!read.refusal.empty()) return refused(400, read.refusal);
        allowed_by = rule_settings_->allowed.match(read.domain);
        most = rule_settings_->most;
    }
    if (allowed_by) return refused(409, "許可の一覧 (dns_filter.allowed_domains) の " + *allowed_by + " に当たるので効かない");
    netwatch::TimedEntry entry;
    entry.value = read.domain;
    entry.reason = reason;
    entry.created_by = actor;
    return entries_.add(std::move(entry), ttl_minutes ? std::optional(static_cast<long long>(*ttl_minutes) * 60000) : std::nullopt, most);
}

netwatch::EntryChange DnsFilter::remove_rule(const std::string& id) {
    if (const auto why = not_ready()) return refused(503, *why);
    return entries_.remove(id);
}

} // namespace excubitor::dnsfilter
