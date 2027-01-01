// Domain: federation
// Taking a request (src/federation/operations/validate.ts, preflight.ts, accept.ts): what would fail anyway is refused
// now, with a code, instead of after the wait in the queue. A daily update that is going on refuses nothing: the
// request waits for its end.
#pragma once

#include "operations/permits.hpp"
#include "operations/request.hpp"
#include "operations/runner.hpp"
#include "operations/store.hpp"
#include "update/checkout.hpp"
#include "update/steps.hpp"

#include <functional>
#include <map>
#include <optional>
#include <string>
#include <variant>

namespace excubitor::operations {

struct Rejection {
    int status = 400;
    std::string error;
    Json detail = nullptr;
};
/** The same request may go through a little later. */
bool may_try_later(const Rejection& rejection);

/** resolveUpdateSource: EXCUBITOR_UPDATE_SOURCE; unset for a value that means nothing. */
std::optional<std::string> update_source(const env::Reader& env);

/** The checkout Excubitor itself runs from: the catalog's entry, else `root`. */
struct SelfCheckout {
    std::string dir;
    std::optional<std::string> repository;
};
SelfCheckout self_checkout(const Json& catalog, const std::string& root);

/** validateOperationRequest after the parsing: may this node do it? An update of a service it lacks becomes a bootstrap. */
std::variant<Request, Rejection> check_request(Request request, const Json& catalog, const std::map<std::string, bool>& coverage,
                                               const std::optional<std::string>& source);

struct PreflightDeps {
    const update::UpdateSteps* steps = nullptr;
    process::ExecCapture exec;
    std::string root;
};
/** preflightOperation: the refusal of an update that could not be done. */
std::optional<Rejection> preflight(const Request& request, const std::string& source, const Json& catalog, bool from_peer, const PreflightDeps& deps);

/** A build whose files are here already (src/revisor-build). */
struct StagedBuild {
    /** The operation's id: the same request is the same operation. */
    std::string id;
    std::string directory;
    std::string digest;
};

struct Requester {
    /** A site's name, or "local". */
    std::string requested_by = "local";
    std::optional<std::string> peer_id;
    /** SHA-256 of the body it came with; unset for this node's own requests. */
    std::optional<std::string> request_digest;
    /** The name the asking site knows it under (kSiteApprovalMeta); unset for a request over HTTPS. */
    std::optional<std::string> approval = {};
    /** When its token expires, and the question to ask before it runs. */
    long long expires_at = 0;
    std::function<bool()> authorize;
    std::optional<StagedBuild> build;
};

struct AcceptDeps {
    const env::Reader* env = nullptr;
    db::SharedDatabase* database = nullptr;
    OperationStore* store = nullptr;
    OperationRunner* runner = nullptr;
    Permits* permits = nullptr;
    SiteTokens* site_tokens = nullptr;
    PreflightDeps preflight;
    std::function<std::string()> new_id;
    std::function<long long()> now_ms;
};

/** A request that was checked and is not in the queue yet. */
struct Prepared {
    NewOperation operation;
    /** Kept in memory only. */
    std::optional<std::string> site_token;
};
std::variant<Prepared, Rejection> prepare(const Json& body, const Json& catalog, const Requester& requester, const AcceptDeps& deps);
/** Puts it into the queue. */
Record enqueue(const Prepared& prepared, const Requester& requester, const AcceptDeps& deps);

/** acceptOperation: both. */
std::variant<Record, Rejection> accept(const Json& body, const Json& catalog, const Requester& requester, const AcceptDeps& deps);

} // namespace excubitor::operations
