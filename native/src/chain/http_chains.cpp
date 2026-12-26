// Domain: service-chain
#include "chain/http_chains.hpp"

#include <algorithm>
#include <memory>
#include <utility>

namespace excubitor::chain {
namespace {

/** Whoever asks over HTTPS is a screen. This service has no users of its own (spec/interface/common.md). */
const portus::ChainPeer kScreen{"browser", ""};

/** What saving and sending may take on top of the time an answer is given. */
constexpr std::chrono::milliseconds kAnswerGrace{5'000};

} // namespace

void HttpChains::send(const portus::ChainOutgoing& frame) {
    {
        std::lock_guard lock(mutex_);
        const auto found = waiting_.find(frame.to.connection);
        if (found == waiting_.end()) return;
        found->second = frame;
    }
    answered_.notify_all();
}

portus::ChainHttpAnswer HttpChains::exchange(std::chrono::milliseconds longest, const std::function<std::optional<portus::ChainError>(const portus::ChainDestination&)>& ask) {
    portus::ChainDestination to;
    to.request_id = 1;
    to.encoding = portus::ChainEncoding::json;
    to.answer_only = true;
    {
        std::lock_guard lock(mutex_);
        to.connection = ++last_connection_;
        waiting_.emplace(to.connection, std::nullopt);
    }
    const auto refusal = ask(to);
    std::optional<portus::ChainOutgoing> answer;
    {
        std::unique_lock lock(mutex_);
        if (!refusal) answered_.wait_for(lock, longest + kAnswerGrace, [&] { return waiting_.at(to.connection).has_value(); });
        answer = std::move(waiting_.at(to.connection));
        waiting_.erase(to.connection);
    }
    chains_->drop_connection(to.connection);
    if (refusal) return portus::chain_http_refusal(*refusal);
    // The ledger could not be written in time: the chain is not lost, and the same request finds it.
    return answer ? portus::chain_http_answer(*answer) : portus::chain_http_refusal(portus::ChainError::unavailable);
}

portus::ChainHttpAnswer HttpChains::start(Start request) {
    const std::chrono::milliseconds longest(std::min<std::int64_t>(request.context.wait_ms.value_or(portus::kChainMaxWaitMs), portus::kChainMaxWaitMs));
    return exchange(longest, [&](const portus::ChainDestination& to) -> std::optional<portus::ChainError> {
        const auto admission = chains_->accept(request.caller.empty() ? kScreen : portus::ChainPeer{request.caller, ""}, request.operation, request.contract_version, request.context, request.digest, to, request.run);
        return admission.kind == portus::ChainAdmission::Kind::refused ? std::optional(admission.error) : std::nullopt;
    });
}

bool HttpChains::known(const portus::ChainContext& context, const std::string& caller) const {
    return chains_->known({caller.empty() ? kScreen.service : caller, context.chain, context.call});
}

portus::ChainHttpAnswer HttpChains::read(const std::string& chain, const std::string& call, const std::string& query) {
    const auto request = portus::parse_chain_http_read(chain, call, query);
    if (!request.value) return portus::chain_http_refusal(400, {"CHAIN_INVALID_ARGUMENT", false, request.problem});
    return exchange(std::chrono::milliseconds(0), [&](const portus::ChainDestination& to) { return chains_->read(kScreen, *request.value, to); });
}

portus::ChainHttpAnswer HttpChains::cancel(const std::string& chain, const std::string& call, const std::string& body) {
    const auto request = portus::parse_chain_http_cancel(chain, call, body);
    if (!request.value) return portus::chain_http_refusal(400, {"CHAIN_INVALID_ARGUMENT", false, request.problem});
    struct Answer {
        std::mutex mutex;
        std::condition_variable ready;
        std::optional<portus::CancelChainReply> reply;
    };
    // Shared: the reply may come after this request gave up.
    const auto answer = std::make_shared<Answer>();
    const auto error = chains_->cancel(kScreen, *request.value, [answer](const portus::CancelChainReply& reply) {
        {
            std::lock_guard lock(answer->mutex);
            answer->reply = reply;
        }
        answer->ready.notify_all();
    });
    if (error) return portus::chain_http_refusal(*error);
    std::unique_lock lock(answer->mutex);
    answer->ready.wait_for(lock, kAnswerGrace, [&] { return answer->reply.has_value(); });
    return answer->reply ? portus::chain_http_cancel_answer(*answer->reply) : portus::chain_http_refusal(portus::ChainError::unavailable);
}

} // namespace excubitor::chain
