// Domain: service-chain
#include "chain/node_chains.hpp"

#include "chain/service_contract.hpp"

#include <portus/cbor.hpp>
#include <portus/chain_envelope_split.hpp>

#include <deque>
#include <exception>
#include <map>
#include <mutex>
#include <utility>

namespace excubitor::chain {
namespace {

/** The screens count from 1 (HttpChains), the services from here. */
constexpr std::uint64_t kFirstNumber = std::uint64_t{1} << 63;

} // namespace

celeritas::Refusal chain_refusal_frame(portus::ChainError error) {
    return {.code = static_cast<std::uint16_t>(error), .retryable = portus::chain_error_retryable(error), .message = portus::to_string(error), .diagnostics = {}};
}

struct NodeChains::State : std::enable_shared_from_this<NodeChains::State> {
    /** One request that was not answered to the end. */
    struct Slot {
        celeritas::Reply reply;
        portus::ChainKey key;
        std::optional<portus::ChainUnit> root;
        std::deque<celeritas::Push> queue;
    };

    State(Dress dress_with, Log log_to) : dress(std::move(dress_with)), log(std::move(log_to)) {}

    /** The slot leaves the map with the lock held and ends without it: its reply may hold the source that calls this again. */
    std::optional<Slot> take(std::uint64_t number) {
        std::lock_guard lock(mutex);
        const auto found = slots.find(number);
        if (found == slots.end()) return std::nullopt;
        std::optional<Slot> out(std::move(found->second));
        slots.erase(found);
        return out;
    }

    std::optional<Slot> close(std::uint64_t number) {
        auto out = take(number);
        if (chains != nullptr) chains->drop_connection(number);
        return out;
    }

    /** The body as the caller's contract has it. Remembers the root's row. Throws what `dress` throws. */
    std::string dressed(const std::string& body, const portus::ChainKey& key, std::optional<portus::ChainUnit>& root, bool& ended) const {
        const auto json = portus::cbor_decode(body);
        auto envelope = json.value ? portus::parse_chain_envelope(*json.value).value : std::nullopt;
        if (!envelope) throw std::runtime_error("an envelope of ours cannot be read");
        if (const auto* row = root_of(*envelope)) root = *row;
        ended = envelope->state != portus::ChainState::pending;
        dress(key, *envelope, root ? &*root : nullptr);
        return portus::encode_chain_envelope(*envelope, portus::ChainEncoding::cbor);
    }

    celeritas::PushSource source(std::uint64_t number) {
        // The connection is gone, or everything was sent: the source ends either way.
        std::shared_ptr<void> guard(nullptr, [state = shared_from_this(), number](void*) { (void)state->close(number); });
        return [state = shared_from_this(), number, guard = std::move(guard)] { return state->next(number); };
    }

    std::optional<celeritas::Push> next(std::uint64_t number) {
        std::optional<celeritas::Push> push;
        bool drained = false;
        {
            std::lock_guard lock(mutex);
            const auto found = slots.find(number);
            if (found == slots.end() || found->second.queue.empty()) return std::nullopt;
            push = std::move(found->second.queue.front());
            found->second.queue.pop_front();
            drained = found->second.queue.empty();
        }
        if (push->last) (void)close(number);
        // What changed meanwhile comes as one.
        else if (drained) chains->set_writable(number, true);
        return push;
    }

    void answer(std::uint64_t number, std::string body, bool ended) {
        if (ended) {
            if (const auto slot = close(number)) (void)slot->reply.finish(std::move(body));
            return;
        }
        std::optional<celeritas::Reply> reply;
        {
            std::lock_guard lock(mutex);
            if (const auto found = slots.find(number); found != slots.end()) reply = found->second.reply;
        }
        // Without its connection the rest waits for a ReadChain on the next one.
        if (reply && !reply->pending(std::move(body), source(number))) (void)close(number);
    }

    void push(std::uint64_t number, std::string body, bool ended) {
        // Before it is queued: the I/O thread may take it at once and ask for the next.
        chains->set_writable(number, false);
        std::optional<celeritas::Reply> reply;
        {
            std::lock_guard lock(mutex);
            if (const auto found = slots.find(number); found != slots.end()) {
                found->second.queue.push_back({.body = std::move(body), .last = ended});
                reply = found->second.reply;
            }
        }
        if (reply) reply->wake();
        else chains->drop_connection(number);
    }

    void send(const portus::ChainOutgoing& frame) {
        const auto number = frame.to.connection;
        portus::ChainKey key;
        std::optional<portus::ChainUnit> root;
        {
            std::lock_guard lock(mutex);
            const auto found = slots.find(number);
            if (found == slots.end()) return;
            key = found->second.key;
            root = found->second.root;
        }
        if (frame.kind == portus::ServiceFrameKind::error) {
            if (const auto slot = close(number)) (void)slot->reply.refuse(chain_refusal_frame(frame.error.value_or(portus::ChainError::unavailable)));
            return;
        }
        std::string body;
        bool ended = false;
        try {
            body = dressed(frame.body, key, root, ended);
        } catch (const std::exception& error) {
            log(40, "chain: an answer to a service could not be made; it can be read again", {{"chain", key.chain}, {"call", key.call}, {"reason", error.what()}});
            const auto slot = close(number);
            if (!slot) return;
            if (frame.kind == portus::ServiceFrameKind::push) slot->reply.release();
            else (void)slot->reply.refuse(chain_refusal_frame(portus::ChainError::unavailable));
            return;
        }
        {
            std::lock_guard lock(mutex);
            if (const auto found = slots.find(number); found != slots.end()) found->second.root = std::move(root);
        }
        if (frame.kind == portus::ServiceFrameKind::push) push(number, std::move(body), ended);
        else answer(number, std::move(body), ended);
    }

    /** The host sends nothing more here: the chain ended, or its pushes go to a later request. */
    void release(std::uint64_t number) {
        {
            std::lock_guard lock(mutex);
            const auto found = slots.find(number);
            if (found == slots.end()) return;
            if (!found->second.queue.empty()) {
                found->second.queue.back().last = true;
                return;
            }
        }
        if (const auto slot = close(number)) slot->reply.release();
    }

    const Dress dress;
    const Log log;
    ServiceChains* chains = nullptr;
    std::mutex mutex;
    std::uint64_t last_number = kFirstNumber;
    std::map<std::uint64_t, Slot> slots;
};

NodeChains::NodeChains(Dress dress, Log log) : state_(std::make_shared<State>(std::move(dress), std::move(log))) {}

NodeChains::~NodeChains() { shut(); }

void NodeChains::use(ServiceChains& chains) { state_->chains = &chains; }

bool NodeChains::send(const portus::ChainOutgoing& frame) {
    if (frame.to.connection < kFirstNumber) return false;
    state_->send(frame);
    return true;
}

void NodeChains::release(const portus::ChainDestination& to) { state_->release(to.connection); }

void NodeChains::ask(const portus::ChainKey& key, const celeritas::Reply& reply, std::optional<portus::ChainUnit> root, const Ask& ask) {
    portus::ChainDestination to;
    to.request_id = 1;
    {
        std::lock_guard lock(state_->mutex);
        to.connection = ++state_->last_number;
        state_->slots.emplace(to.connection, State::Slot{reply, key, std::move(root), {}});
    }
    auto refusal = ask(to);
    if (!refusal) return;
    (void)state_->close(to.connection);
    (void)reply.refuse(std::move(*refusal));
}

void NodeChains::shut() {
    std::map<std::uint64_t, State::Slot> left;
    {
        std::lock_guard lock(state_->mutex);
        left.swap(state_->slots);
    }
    state_->chains = nullptr;
}

} // namespace excubitor::chain
