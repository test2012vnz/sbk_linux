#include <sbk_edge/manager/mx05_alarm_ipc.hpp>

#include <algorithm>
#include <set>
#include <stdexcept>

namespace sbk::edge::manager {
namespace {
namespace mc = ipc::manager_config;
using namespace std::chrono_literals;

mc::Payload reply(Mx05CommandResult result) {
    using Command = Mx05CommandResult;
    using Outcome = mc::AlarmAckOutcome;
    switch (result) {
        case Command::accepted: return mc::AlarmAckReply{Outcome::acknowledged};
        case Command::already_acknowledged: return mc::AlarmAckReply{Outcome::already_acknowledged};
        case Command::stale_manager: return mc::AlarmAckReply{Outcome::stale_manager};
        case Command::occurrence_not_active: return mc::AlarmAckReply{Outcome::occurrence_not_active};
        case Command::forbidden: return mc::Error{ipc::ErrorCode::forbidden};
        case Command::deadline_expired: return mc::Error{ipc::ErrorCode::deadline_expired};
        case Command::busy: return mc::Error{ipc::ErrorCode::busy};
        case Command::stopped: return mc::Error{ipc::ErrorCode::shutting_down};
        case Command::storage_unavailable: return mc::Error{ipc::ErrorCode::internal};
    }
    return mc::Error{ipc::ErrorCode::internal};
}

auto nanos(Mx05Clock::time_point time) {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(time.time_since_epoch()).count();
}
}

Mx05AlarmService::Poll make_mx05_telemetry_poll(ipc::QueryClientOptions options) {
    auto peer = std::make_shared<ipc::QueryClient>(std::move(options));
    return [peer](Mx05Clock::time_point deadline) -> std::optional<ipc::TelemetrySnapshot> {
        const auto result = peer->query(ipc::Query::telemetry_snapshot, deadline);
        if (!result.successful()) { return {}; }
        const auto* snapshot = std::get_if<ipc::TelemetrySnapshot>(&result.message->payload);
        return snapshot ? std::optional{*snapshot} : std::nullopt;
    };
}

Mx05AlarmIpc::Mx05AlarmIpc(std::shared_ptr<Mx05AlarmService> service, Actors actors)
    : service_(std::move(service)), actors_(std::move(actors)) {
    std::set<observability::AlarmActorId> used;
    if (!service_ || actors_.size() > 16) { throw std::invalid_argument("mx05_ipc_settings"); }
    for (const auto& [account, actor] : actors_) {
        if (!mc::valid_alarm_account(account) || !actor || !used.insert(actor).second) {
            throw std::invalid_argument("mx05_ipc_actor");
        }
    }
    pending_.reserve(mx05_command_limit);
}

std::optional<mc::Payload> Mx05AlarmIpc::handle(const mc::RequestContext& context, const mc::Payload& request) {
    if (context.principal != mx05_web_principal) { return mc::Error{ipc::ErrorCode::forbidden}; }
    if (context.deadline_ns <= context.now_ns) { return mc::Error{ipc::ErrorCode::deadline_expired}; }
    if (std::holds_alternative<mc::GetAlarmView>(request)) {
        const auto state = service_->view();
        if (!state.running) { return mc::Error{ipc::ErrorCode::view_unavailable}; }
        mc::AlarmView view{state.manager_epoch.bytes, {}, {}};
        if (state.active) {
            const auto& active = *state.active;
            view.active = mc::AlarmOccurrence{active.rule, active.rule_revision, active.id, active.acknowledgment.has_value()};
        }
        if (state.reading) {
            const auto& reading = *state.reading;
            const auto end = std::min({reading.oldest + reading.capture.max_age,
                reading.capture.captured_at + reading.capture.max_age,
                reading.oldest + std::chrono::milliseconds{mx05_production_rule.max_sample_age_ms}});
            if (nanos(end) > context.now_ns) {
                view.reading = mc::AlarmReading{reading.kilowatts, nanos(reading.oldest), nanos(end)};
            }
        }
        return view;
    }
    const auto* ack = std::get_if<mc::AlarmAckRequest>(&request);
    if (!ack) { return mc::Error{ipc::ErrorCode::unsupported_operation}; }
    const auto actor = actors_.find(ack->account);
    if (actor == actors_.end()) { return mc::Error{ipc::ErrorCode::forbidden}; }
    const auto pending = std::find_if(pending_.begin(), pending_.end(), [&](const Pending& job) {
        return job.session == context.transport_session && job.request == context.request_id;
    });
    if (pending != pending_.end()) {
        if (pending->result.wait_for(0s) != std::future_status::ready) { return std::nullopt; }
        const auto result = pending->result.get();
        pending_.erase(pending);
        return reply(result);
    }
    if (pending_.size() == mx05_command_limit) { return mc::Error{ipc::ErrorCode::busy}; }
    const auto deadline = Mx05Clock::time_point{std::chrono::nanoseconds{context.deadline_ns}};
    auto admission = service_->queue_ack({{ack->manager_epoch}, ack->rule_id, ack->occurrence_id}, actor->second, deadline);
    if (const auto* result = std::get_if<Mx05CommandResult>(&admission)) { return reply(*result); }
    pending_.push_back({context.transport_session, context.request_id, context.deadline_ns,
        std::get<std::future<Mx05CommandResult>>(std::move(admission))});
    return std::nullopt;
}

void Mx05AlarmIpc::tick(std::int64_t now) {
    std::erase_if(pending_, [&](const Pending& job) { return now >= job.deadline_ns; });
}

void Mx05AlarmIpc::closed() noexcept { pending_.clear(); }

}  // namespace sbk::edge::manager
