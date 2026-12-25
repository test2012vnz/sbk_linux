#include <sbk_edge/manager/config_ipc_adapter.hpp>
#include <sbk_edge/ipc/manager_config/codec.hpp>
#include "config_apply_state.hpp"
#include <openssl/rand.h>
#include <algorithm>
#include <stdexcept>
#include <utility>

namespace sbk::edge::manager {
namespace {
namespace mc = ipc::manager_config;
using ipc::Uuid;
using ipc::ErrorCode;
using Clock = std::chrono::steady_clock;
constexpr auto participant_timeout = std::chrono::seconds(3);
constexpr auto revoke_timeout = std::chrono::seconds(1);
constexpr auto revoke_retry = std::chrono::milliseconds(100);
Clock::time_point time_at(std::int64_t nanoseconds) { return Clock::time_point{std::chrono::nanoseconds(nanoseconds)}; }
template<std::size_t N> std::array<std::uint8_t, N> unhex(std::string_view text) {
    if (text.size() != 2 * N) { throw std::invalid_argument("config_ipc_identity"); }
    std::array<std::uint8_t, N> out{};
    const auto digit = [](char c) -> unsigned {
        if (c >= '0' && c <= '9') { return static_cast<unsigned>(c - '0'); }
        if (c >= 'a' && c <= 'f') { return static_cast<unsigned>(c - 'a' + 10); }
        throw std::invalid_argument("config_ipc_identity");
    };
    for (std::size_t i = 0; i < N; ++i) { out[i] = static_cast<std::uint8_t>((digit(text[2*i]) << 4U) | digit(text[2*i+1])); }
    return out;
}
OwnerId to_owner(const Uuid& bytes) {
    OwnerId out{};
    constexpr char digits[] = "0123456789abcdef";
    for (std::size_t i = 0; i < bytes.size(); ++i) { out[2*i] = digits[bytes[i] >> 4U]; out[2*i+1] = digits[bytes[i] & 15U]; }
    return out;
}
Uuid identity() {
    Uuid value{};
    if (RAND_bytes(value.data(), static_cast<int>(value.size())) != 1 || !valid_owner_id(to_owner(value))) {
        throw std::runtime_error("config_ipc_entropy");
    }
    return value;
}
mc::Version version(const storage::ConfigVersion& v) {
    return {unhex<16>(v.store_id), v.binding_id, unhex<16>(v.config_epoch), v.revision, unhex<16>(v.generation_id)};
}
mc::OwnerStatus status(const OwnerView& view) {
    const auto& s = view.status();
    mc::OwnerStatus result{unhex<16>(id_text(s.instance)), s.revision,
        static_cast<mc::Lifecycle>(static_cast<int>(s.lifecycle) + 1),
        static_cast<mc::Readiness>(static_cast<int>(s.readiness) + 1), {},
        static_cast<mc::ApplyPhase>(static_cast<int>(s.apply_phase) + 1),
        static_cast<mc::ResetPhase>(static_cast<int>(s.reset.phase) + 1)};
    if (view.authoritative() && s.lifecycle == OwnerLifecycle::running && s.readiness == ConfigReadiness::ready && view.version()) {
        result.current = version(*view.version());
    }
    return result;
}
mc::Projection projection(const config::SiteConfig& value, ipc::ProfileHash hash) {
    mc::Projection result{hash, {}, mc::Site{value.site_id, value.display_name, value.description}};
    const auto digest = mc::projection_digest(result);
    if (!digest.successful()) { throw std::runtime_error("config_ipc_projection"); }
    result.digest = *digest.value;
    return result;
}
mc::Projection projection(const config::NetworkConfig& value, ipc::ProfileHash hash) {
    mc::Network network;
    for (const auto& p : value.ethernet) {
        mc::Ethernet port{p.port_id, static_cast<mc::EthernetRole>(static_cast<int>(p.role) + 1), {}};
        if (p.ipv4) {
            if (p.ipv4->mode == config::Ipv4Mode::dhcp) { port.ipv4 = mc::Dhcp{}; }
            else {
                const auto& ip = p.ipv4->static_config.value();
                port.ipv4 = mc::StaticIpv4{ip.address, ip.prefix_length, ip.gateway, ip.dns};
            }
        }
        network.ports.push_back(std::move(port));
    }
    mc::Projection result{hash, {}, mc::Network{}};
    if (value.policy_v2) { result.payload = mc::NetworkV2{std::move(network), *value.policy_v2}; }
    else { result.payload = std::move(network); }
    const auto digest = mc::projection_digest(result);
    if (!digest.successful()) { throw std::runtime_error("config_ipc_projection"); }
    result.digest = *digest.value;
    return result;
}
mc::Error error(OwnerOutcome outcome) {
    switch (outcome) {
    case OwnerOutcome::denied: return {ErrorCode::forbidden};
    case OwnerOutcome::busy: return {ErrorCode::busy};
    case OwnerOutcome::invalid: return {ErrorCode::bad_request};
    case OwnerOutcome::cancelled: return {ErrorCode::deadline_expired};
    case OwnerOutcome::capacity: return {ErrorCode::resource_limit};
    default: return {ErrorCode::view_unavailable};
    }
}
class Adapter final : public mc::Handler {
    struct Slot {
        std::shared_ptr<ConfigOwner> owner;
        std::string principal;
        Uuid transport;
        mc::ParticipantSession session;
        std::shared_ptr<detail::ParticipantLifetime> lifetime;
        Clock::time_point close_deadline{}, retry_at{};
        OperationHandle opened, receipt, revoked;
        bool registered{}, closing{};
        std::optional<OwnerOutcome> open_error;
        std::optional<mc::SubmitReceipt> pending, latest;
        std::optional<mc::Error> receipt_error;
        ApplyLease lease;
        std::optional<mc::Delivery> delivery;
        std::optional<mc::NetworkObservation> observation;
    };
    struct Closed { std::string principal; Uuid transport; mc::ParticipantSession session; };
public:
    explicit Adapter(ConfigIpcOptions options)
        : options_(std::move(options)), hardware_(unhex<32>(options_.hardware->sha256())) {}
    void tick(std::int64_t now) override {
        if (!slot_) { return; }
        auto& s = *slot_;
        const auto at = time_at(now);
        if (const auto* result = s.opened.result()) {
            s.registered = result->outcome == OwnerOutcome::accepted || result->outcome == OwnerOutcome::no_change;
            if (!s.registered) { s.open_error = result->outcome; }
            s.opened = {};
        }
        if (const auto* result = s.receipt.result()) {
            if (result->outcome == OwnerOutcome::accepted) {
                s.latest = s.pending;
                if (s.pending->outcome != mc::Outcome::accepted) { clear_delivery(s); }
            } else { s.receipt_error = error(result->outcome); }
            s.receipt = {};
        }
        if (s.delivery && s.delivery->key.deadline_ns - now <= ipc::limits::age_guard_ns) { clear_delivery(s); }
        const auto owner = options_.owner();
        const bool owner_running = s.owner->diagnostics().lifecycle == OwnerLifecycle::running;
        if (owner != s.owner || !s.lifetime->valid(at) || !owner_running ||
            !options_.authorize(s.principal, OwnerAction::take_apply) ||
            !options_.authorize(s.principal, OwnerAction::receive_receipt)) { begin_close(s, at); }
        if (!s.closing) { return; }
        if (options_.observation) { options_.observation({}); }
        if (at >= s.close_deadline) { slot_.reset(); return; }
        if (s.opened || s.receipt) { return; }
        if (!s.registered || !owner_running) { finish_close(s); return; }
        if (s.revoked) {
            if (const auto* result = s.revoked.result()) {
                if (result->outcome == OwnerOutcome::accepted || result->outcome == OwnerOutcome::no_change) { finish_close(s); return; }
                if (result->outcome == OwnerOutcome::denied) { slot_.reset(); return; }
                s.revoked = {};
            }
        }
        if (!s.revoked && at >= s.retry_at) {
            s.retry_at = at + revoke_retry;
            auto revoke = submit(s, OwnerAction::revoke_session, s.close_deadline);
            if (revoke.outcome == OwnerOutcome::denied) { slot_.reset(); return; }
            s.revoked = std::move(revoke.handle);
        }
    }
    void closed() noexcept override {
        if (options_.observation) { options_.observation({}); }
        // Exact-token revoke is safe if a new transport has already registered.
        if (slot_) {
            slot_->lifetime->invalidate();
            try { if (!slot_->revoked) { (void)submit(*slot_, OwnerAction::revoke_session, Clock::now() + revoke_timeout); } } catch (...) {}
        }
        slot_.reset();
        closed_.reset();
    }
    std::optional<mc::Payload> handle(const mc::RequestContext& ctx, const mc::Payload& payload) override {
        tick(ctx.now_ns);
        if (const auto* wan = std::get_if<mc::WanOperationRequest>(&payload)) {
            if (!options_.wan) { return mc::Error{ErrorCode::unsupported_operation}; }
            return options_.wan(*wan, time_at(ctx.deadline_ns));
        }
        const auto owner = options_.owner();
        const auto reader = options_.authorize(ctx.principal, OwnerAction::read_view);
        if (!reader) { return mc::Error{ErrorCode::forbidden}; }
        auto view = owner ? owner->acquire_view(*reader) : ViewResult{};
        if (view.outcome == OwnerOutcome::denied) { return mc::Error{ErrorCode::forbidden}; }
        if (view.outcome == OwnerOutcome::busy) { return mc::Error{ErrorCode::busy}; }
        if (!view.lease) { return mc::Unavailable{mc::UnavailableReason::owner_bootstrapping, {}}; }
        const auto& pinned = view.lease.view();
        auto stamp = status(pinned);
        if (slot_ && stamp.instance != slot_->session.owner) { begin_close(*slot_, time_at(ctx.now_ns)); }
        if (std::holds_alternative<mc::GetOwnerStatus>(payload)) { return stamp; }
        if (const auto* close = std::get_if<mc::CloseParticipant>(&payload)) { return close_peer(ctx, close->session); }
        if (!stamp.current) {
            if (slot_) { begin_close(*slot_, time_at(ctx.now_ns)); }
            return mc::Unavailable{mc::UnavailableReason::owner_not_ready, stamp};
        }
        const bool network_v2 = pinned.network()->policy_v2.has_value();
        if (network_v2 && slot_ && !slot_->lifetime->supports_network_v2()) {
            begin_close(*slot_, time_at(ctx.now_ns));
        }
        if (const auto* desired = std::get_if<mc::GetDesired>(&payload)) {
            if (desired->expected && desired->expected != stamp.current) { return mc::Error{ErrorCode::view_changed}; }
            if (desired->kind == mc::ProjectionKind::network && network_v2 && !ctx.network_read_v2) {
                return mc::Error{ErrorCode::unsupported_feature};
            }
            auto projected = desired->kind == mc::ProjectionKind::site ?
                projection(*pinned.site(), hardware_) : projection(*pinned.network(), hardware_);
            return mc::Desired{std::move(stamp), std::move(projected)};
        }
        if (const auto* get = std::get_if<mc::GetNetworkObservation>(&payload)) {
            return read_observation(ctx.now_ns, get->expected, stamp);
        }
        if (const auto* publish = std::get_if<mc::PublishNetworkObservation>(&payload)) {
            return publish_observation(ctx, publish->session, publish->snapshot, stamp, *pinned.network(), pinned.status().apply_id);
        }
        if (const auto* proof = std::get_if<mc::PublishNetworkPolicyProof>(&payload)) {
            return publish_observation(ctx, proof->session, proof->snapshot, stamp, *pinned.network(), pinned.status().apply_id);
        }
        if (network_v2 && !ctx.network_apply_v2) { return mc::Error{ErrorCode::unsupported_feature}; }
        if (std::holds_alternative<mc::OpenParticipant>(payload)) { return open(ctx, owner, stamp); }
        if (const auto* get = std::get_if<mc::GetApply>(&payload)) { return deliver(ctx, get->session, std::move(stamp)); }
        if (const auto* receipt = std::get_if<mc::SubmitReceipt>(&payload)) { return accept(ctx, *receipt, stamp); }
        return mc::Error{ErrorCode::unsupported_operation};
    }

private:
    ConfigIpcOptions options_;
    ipc::ProfileHash hardware_;
    std::optional<Slot> slot_;
    std::optional<Closed> closed_;
    mc::Payload read_observation(std::int64_t now, const mc::Version& expected, const mc::OwnerStatus& stamp) const {
        if (stamp.current != expected) { return mc::Error{ErrorCode::view_changed}; }
        if (!slot_ || slot_->closing || !slot_->registered || !slot_->observation || stamp.apply != mc::ApplyPhase::applied) {
            return mc::NetworkObservationView{};
        }
        const auto& cached = *slot_->observation;
        if (cached.version != expected || cached.sampled_ns > now) { return mc::NetworkObservationView{}; }
        if (now - cached.sampled_ns >= mc::network_observation_max_age_ns) { return mc::NetworkObservationView{{}, cached.sampled_ns}; }
        auto snapshot = cached;
        snapshot.policy.reset();
        mc::expire_network_leases(snapshot);
        if (snapshot.ports.empty() && !snapshot.dns) { return mc::NetworkObservationView{}; }
        return mc::NetworkObservationView{std::move(snapshot), {}};
    }
    mc::Payload publish_observation(const mc::RequestContext& ctx, const mc::ParticipantSession& session,
        const mc::NetworkObservation& sample, const mc::OwnerStatus& stamp, const config::NetworkConfig& network,
        const OwnerId& active_apply) {
        if (!slot_ || !matches(*slot_, ctx, session) || slot_->closing || !slot_->registered ||
            !options_.authorize(ctx.principal, OwnerAction::take_apply)) { return mc::Error{ErrorCode::forbidden}; }
        auto& slot = *slot_;
        if (stamp.current != sample.version || stamp.apply != mc::ApplyPhase::applied || !slot.latest ||
            slot.latest->key.version != sample.version || slot.latest->outcome != mc::Outcome::applied) {
            return mc::Error{ErrorCode::view_changed};
        }
        if (sample.policy && (!network.policy_v2 || sample.policy->apply != slot.latest->key.apply ||
            sample.policy->apply != unhex<16>(id_text(active_apply)) ||
            sample.policy->tunnel_open != (network.policy_v2->ipsec && network.policy_v2->ipsec->enabled))) {
            return mc::Error{ErrorCode::view_changed};
        }
        const auto port_config = [&](std::string_view id) {
            return std::find_if(network.ethernet.begin(), network.ethernet.end(), [id](const auto& entry) {
                return entry.port_id == id;
            });
        };
        if (sample.hardware != hardware_ || sample.sampled_ns > ctx.now_ns ||
            ctx.now_ns - sample.sampled_ns >= mc::network_observation_max_age_ns ||
            std::any_of(sample.ports.begin(), sample.ports.end(), [&](const auto& port) {
                const auto entry = port_config(port.id);
                return entry == network.ethernet.end() ||
                    (entry->role == config::EthernetRole::disabled && port.address) ||
                    (port.gateway && entry->role != config::EthernetRole::wan);
            })) { return mc::Error{ErrorCode::bad_request}; }
        if (sample.dns) {
            const auto& dns = *sample.dns;
            const auto source = dns.source_port_id ? port_config(*dns.source_port_id) : network.ethernet.end();
            if (dns.sampled_ns > ctx.now_ns || (!dns.servers.empty() && !dns.source_port_id) ||
                (dns.source_port_id && (source == network.ethernet.end() || source->role != config::EthernetRole::wan))) {
                return mc::Error{ErrorCode::bad_request};
            }
        }
        if (slot.observation && (sample.sequence <= slot.observation->sequence ||
            sample.sampled_ns <= slot.observation->sampled_ns)) {
            if (sample != *slot.observation) { return mc::Error{ErrorCode::bad_request}; }
        } else {
            slot.observation = sample;
            if (options_.observation) { options_.observation(std::make_shared<const mc::NetworkObservation>(sample)); }
        }
        if (sample.policy) { return mc::NetworkPolicyProofAck{sample.sequence}; }
        return mc::NetworkObservationAck{sample.sequence};
    }
    static bool matches(const Slot& s, const mc::RequestContext& ctx, const mc::ParticipantSession& session) {
        return s.principal == ctx.principal && s.transport == ctx.transport_session && s.session == session;
    }
    static void clear_delivery(Slot& s) { s.delivery.reset(); s.lease = {}; }
    static void begin_close(Slot& s, Clock::time_point at) {
        if (s.closing) { return; }
        s.closing = true;
        s.lifetime->invalidate();
        s.close_deadline = at + revoke_timeout;
        s.retry_at = at;
        clear_delivery(s);
    }
    void finish_close(const Slot& s) {
        closed_ = Closed{s.principal, s.transport, s.session};
        slot_.reset();
    }
    Submission submit(Slot& s, OwnerAction action, Clock::time_point deadline, const ApplyReceipt* receipt = nullptr) {
        const auto auth = options_.authorize(s.principal, action);
        if (!auth) { return {OwnerOutcome::denied, {}}; }
        ParticipantSession session{Participant::network, to_owner(s.session.epoch)};
        OwnerRequest request;
        request.action = action; request.auth = *auth;
        request.operation_id = to_owner(identity()); request.trace_id = request.operation_id;
        request.deadline = deadline; request.session = &session; request.receipt = receipt;
        if (action == OwnerAction::register_session) { request.session_lifetime = s.lifetime; }
        return s.owner->submit(request);
    }
    std::optional<mc::Payload> open(const mc::RequestContext& ctx, const std::shared_ptr<ConfigOwner>& owner, const mc::OwnerStatus& stamp) {
        if (slot_) {
            auto& s = *slot_;
            if (!matches(s, ctx, s.session) || s.closing) { return mc::Error{ErrorCode::busy}; }
            if (s.open_error) { const auto failure = error(*s.open_error); slot_.reset(); return failure; }
            if (!s.registered) { return {}; }
            if (!options_.authorize(ctx.principal, OwnerAction::register_session)) { return mc::Error{ErrorCode::forbidden}; }
            return s.session;
        }
        Slot next;
        next.owner = owner; next.principal = ctx.principal; next.transport = ctx.transport_session;
        next.session = {stamp.instance, identity()};
        next.lifetime = std::make_shared<detail::ParticipantLifetime>(time_at(ctx.now_ns) + participant_timeout,
            ctx.network_apply_v2);
        const auto deadline = time_at(ctx.deadline_ns);
        auto submission = submit(next, OwnerAction::register_session, deadline);
        if (submission.outcome != OwnerOutcome::accepted) { return error(submission.outcome); }
        next.opened = std::move(submission.handle);
        slot_ = std::move(next);
        return {};
    }
    std::optional<mc::Payload> close_peer(const mc::RequestContext& ctx, const mc::ParticipantSession& session) {
        if (!options_.authorize(ctx.principal, OwnerAction::revoke_session)) { return mc::Error{ErrorCode::forbidden}; }
        if (closed_ && closed_->session == session && closed_->principal == ctx.principal && closed_->transport == ctx.transport_session) {
            return mc::CloseAck{session};
        }
        if (!slot_ || !matches(*slot_, ctx, session)) {
            return mc::Error{ErrorCode::forbidden};
        }
        begin_close(*slot_, time_at(ctx.now_ns));
        return {};
    }
    mc::Payload deliver(const mc::RequestContext& ctx, const mc::ParticipantSession& session, mc::OwnerStatus stamp) {
        if (!slot_ || !matches(*slot_, ctx, session) || !slot_->registered || slot_->closing) { return mc::Error{ErrorCode::forbidden}; }
        auto& s = *slot_;
        const auto auth = options_.authorize(ctx.principal, OwnerAction::take_apply);
        if (!auth) { return mc::Error{ErrorCode::forbidden}; }
        s.lifetime->renew(time_at(ctx.now_ns) + participant_timeout);
        if (s.delivery && (stamp.current != s.delivery->key.version || stamp.apply != mc::ApplyPhase::applying)) { clear_delivery(s); }
        if (!s.delivery && stamp.apply == mc::ApplyPhase::applying) {
            auto lease = s.owner->take_apply(*auth, {Participant::network, to_owner(session.epoch)});
            if (lease) {
                const auto& envelope = lease.envelope();
                const auto target = version(envelope.version());
                const auto deadline = std::chrono::duration_cast<std::chrono::nanoseconds>(envelope.deadline().time_since_epoch()).count();
                if (envelope.network() && stamp.current == target && deadline - ctx.now_ns > ipc::limits::age_guard_ns &&
                    unhex<16>(id_text(envelope.manager_instance())) == session.owner) {
                    auto projected = projection(*envelope.network(), hardware_);
                    mc::DeliveryKey key{session, unhex<16>(id_text(envelope.apply_id())), target, projected.digest, deadline};
                    s.delivery = mc::Delivery{std::move(key), std::move(projected)};
                    s.lease = std::move(lease);
                    s.latest.reset(); s.pending.reset(); s.receipt_error.reset();
                }
            }
        }
        return mc::ApplyDelivery{std::move(stamp), s.delivery};
    }
    std::optional<mc::Payload> accept(const mc::RequestContext& ctx, const mc::SubmitReceipt& receipt, const mc::OwnerStatus& stamp) {
        if (!slot_ || !matches(*slot_, ctx, receipt.key.session) || slot_->closing || !slot_->registered ||
            !options_.authorize(ctx.principal, OwnerAction::receive_receipt)) { return mc::Error{ErrorCode::forbidden}; }
        auto& s = *slot_;
        if (ctx.now_ns >= receipt.key.deadline_ns - ipc::limits::age_guard_ns) { return mc::Error{ErrorCode::deadline_expired}; }
        if (stamp.current != receipt.key.version) { return mc::Error{ErrorCode::view_changed}; }
        if (s.latest && s.latest->key == receipt.key && receipt.sequence <= s.latest->sequence) {
            if (*s.latest == receipt) {
                s.lifetime->renew(time_at(ctx.now_ns) + participant_timeout);
                return mc::ReceiptAck{*s.latest};
            }
            return mc::Error{ErrorCode::bad_request, receipt.sequence == s.latest->sequence ? mc::Reason::receipt_conflict : mc::Reason::receipt_stale};
        }
        if (!s.delivery || s.delivery->key != receipt.key || stamp.apply != mc::ApplyPhase::applying) {
            return mc::Error{ErrorCode::bad_request, mc::Reason::receipt_stale};
        }
        if (s.receipt) {
            if (s.pending == receipt) { return {}; }
            return mc::Error{ErrorCode::busy};
        }
        if (s.receipt_error && s.pending == receipt) {
            const auto failure = *s.receipt_error; s.receipt_error.reset(); s.pending.reset(); return failure;
        }
        const auto& env = s.lease.envelope();
        ApplyReceipt local{env.manager_instance(), env.apply_id(), env.version(), Participant::network, env.session_epoch(),
            receipt.sequence, static_cast<ReceiptOutcome>(static_cast<int>(receipt.outcome) - 1)};
        const auto limit = std::min(ctx.deadline_ns, receipt.key.deadline_ns - ipc::limits::age_guard_ns);
        auto submitted = submit(s, OwnerAction::receive_receipt, Clock::time_point{std::chrono::nanoseconds(limit)}, &local);
        if (submitted.outcome != OwnerOutcome::accepted) { return error(submitted.outcome); }
        s.pending = receipt; s.receipt = std::move(submitted.handle); s.receipt_error.reset();
        return {};
    }
};
}
std::shared_ptr<mc::Handler> make_config_ipc_adapter(ConfigIpcOptions options) {
    if (!options.owner || !options.authorize || !options.hardware) { throw std::invalid_argument("config_ipc_options"); }
    return std::make_shared<Adapter>(std::move(options));
}
}
