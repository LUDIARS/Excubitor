// Domain: federation
#include "operations/site_sources.hpp"

#include "common/temp_folder.hpp"
#include "operations/mesh_source.hpp"
#include "operations/site_operations.hpp"

#include <lapilli/crypto.hpp>
#include <lapilli/text.hpp>
#include <portus/cbor.hpp>

#include <utility>

namespace excubitor::operations {
namespace {

using chain::OwnError;
using federation::Caller;
using federation::Refusal;
using portus::ChainTree;
using portus::UnitEffect;

/** The number the ledger keeps. */
constexpr std::uint16_t kRecorded = 17;

void refuse(const celeritas::Reply& reply, OwnError error, const std::string& message = {}) { (void)reply.refuse(chain::own_refusal(error, message)); }

/** The text of a parameter; empty when it is none. */
std::string text_of(const portus::Json& params, const char* name) {
    const auto* value = params.find(name);
    return value != nullptr && value->is_string() ? value->as_string() : std::string();
}

} // namespace

portus::ChainOperation bundle_chain_declaration() {
    portus::ChainOperation out;
    out.operation = kRecorded;
    out.root_name = "git-bundle";
    out.timeout_ms = kBundleTimeoutMs;
    out.read_only = true;
    out.required_units = 3;
    out.required_depth = 2;
    return out;
}

std::vector<celeritas::Operation> SiteSources::operations(chain::OwnWork& work) {
    return {work.operation(chain::kSiteBundleCreate, [this](const auto& asked, const auto& reply) { create(asked, reply); }),
            work.operation(chain::kSiteFileRead, [this](const auto& asked, const auto& reply) { read(asked, reply); })};
}

std::optional<Refusal> SiteSources::refused(const std::string& service, const std::string& grant, const std::string& repository) const {
    const auto admitted = deps_.auth->linked(service, grant, deps_.is_key_of);
    if (const auto* refusal = std::get_if<Refusal>(&admitted)) return *refusal;
    if (std::get<Caller>(admitted).permits("bundle", "repository:" + repository, deps_.now_ms())) return std::nullopt;
    return Refusal{403, "bundle_grant_required"};
}

void SiteSources::create(const celeritas::Request& request, const celeritas::Reply& reply) {
    for (const auto& [name, value] : request.params.members()) {
        if (name != "ctx" && name != "grant" && name != "repo") return refuse(reply, OwnError::invalid_argument, name + " is not a part of this request");
    }
    const auto* ctx = request.params.find("ctx");
    const auto context = portus::parse_chain_context(ctx != nullptr ? *ctx : portus::Json());
    if (!context.value) return refuse(reply, OwnError::invalid_argument, context.problem);
    const std::string repository = text_of(request.params, "repo");
    if (!is_repository_name(repository)) return refuse(reply, OwnError::invalid_argument, "repo is not <owner>/<name>");
    const std::string& service = request.caller.service;
    chain::OwnStart start{kRecorded, 1, *context.value, portus::chain_request_digest(kRecorded, 1, portus::Json::object({{"repo", repository}})), [](const portus::ChainKey&) {}};
    // One that is there already is only read.
    if (!deps_.chains->known({service, context.value->chain, context.value->call})) {
        if (const auto refusal = refused(service, text_of(request.params, "grant"), repository)) return (void)reply.refuse(link_refusal(*refusal));
        auto lease = places_.take(lapilli::text::ascii_lower(repository));
        if (!lease) return refuse(reply, OwnError::busy);
        start.run = [this, repository, lease = std::move(lease)](const portus::ChainKey& key) {
            work_.start([this, repository, key, lease](const std::atomic<bool>&) { make(key, repository); });
        };
    }
    chain::start_chain(*deps_.chains, *deps_.carriage, service, reply, std::move(start));
}

void SiteSources::make(const portus::ChainKey& key, const std::string& repository) const {
    std::string unit;
    const auto change = [&](const std::function<void(ChainTree&, std::int64_t)>& work) { deps_.chains->change(key, work); };
    const auto begin = [&](const char* name) {
        change([&](ChainTree& tree, std::int64_t now_ms) {
            if (unit.empty()) (void)tree.start(key.call, now_ms);
            unit = tree.add(key.call, {.name = name, .key = {}, .after = unit, .start = true, .req = {}}, now_ms).unit;
        });
    };
    const auto end = [&](const portus::Json& data) {
        change([&](ChainTree& tree, std::int64_t now_ms) {
            (void)tree.finish(unit, now_ms);
            (void)tree.set_data(data, now_ms);
            (void)tree.finish(key.call, now_ms);
        });
    };
    const auto fail = [&](const char* kind, bool later) {
        change([&](ChainTree& tree, std::int64_t now_ms) {
            (void)tree.fail(unit, {kind, later, {}}, UnitEffect::none, now_ms);
            (void)tree.finish(key.call, now_ms);
        });
    };

    begin("find-main");
    const auto checkout = find_repository_checkout(*deps_.catalog(), repository);
    if (!checkout) return fail("repository-not-found", false);
    const auto main = main_commit(*checkout, deps_.exec);
    if (!main) return fail("main-not-found", false);
    change([&](ChainTree& tree, std::int64_t now_ms) {
        (void)tree.set_result(unit, portus::Json::object({{"main", *main}}));
        (void)tree.finish(unit, now_ms);
    });
    begin("create-bundle");
    try {
        const auto bundle = create_main_bundle(*checkout, std::nullopt, deps_.exec);
        if (bundle.status != 0 || !bundle.folder) return fail("git-failed", true);
        // Looked at again when it is fetched: it may have taken longer than the permission lives.
        const auto note = deps_.files->hold(key.service, bundle.path, bundle.folder, [this, service = key.service, repository](const std::string& grant) -> std::optional<std::string> {
            const auto refusal = refused(service, grant, repository);
            return refusal ? std::optional(refusal->error) : std::nullopt;
        });
        auto data = note.json();
        data.set("upToDate", false);
        data.set("main", *main);
        end(data);
    } catch (const std::exception&) {
        fail("git-failed", true);
    }
}

void SiteSources::read(const celeritas::Request& request, const celeritas::Reply& reply) const {
    const auto* offset = request.params.find("offset");
    const std::string ref = text_of(request.params, "ref");
    if (ref.empty() || offset == nullptr || !offset->is_number() || offset->as_number() < 0) return refuse(reply, OwnError::invalid_argument);
    const auto piece = deps_.files->read(request.caller.service, ref, static_cast<std::uint64_t>(offset->as_number()), text_of(request.params, "grant"));
    if (piece.refusal) return (void)reply.refuse(chain::own_refusal(*piece.refusal == "authority_unavailable" ? OwnError::unavailable : OwnError::forbidden, *piece.refusal, false));
    (void)reply.finish(portus::cbor_encode(portus::Json::object({{"data", lapilli::crypto::base64_encode(piece.bytes)}, {"last", piece.last}})).bytes.value());
}

} // namespace excubitor::operations
