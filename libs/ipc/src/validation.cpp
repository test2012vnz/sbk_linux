#include <sbk_edge/ipc/time.hpp>
#include "internal.hpp"
#include <cmath>

namespace sbk::edge::ipc {
namespace detail {
namespace {
bool failure_valid(const std::optional<RuntimeFailure>& failure) {
    if (!failure) { return true; }
    const auto code = static_cast<int>(failure->code);
    return code >= 1 && code <= 16 && (!failure->resource || key_valid(*failure->resource)) && reason_valid(failure->detail);
}
bool production_record_valid(const ResourceRecord& row, const Snapshot& snapshot, bool uart_mode) {
    using namespace domain;
    const bool ethernet = row.key.kind == ResourceKind::ethernet;
    const bool uart = uart_mode && row.key.kind == ResourceKind::rs485;
    if ((!ethernet && row.key.kind != ResourceKind::rs485) || row.simulated_link ||
        (row.node_present && !uart) || (uart && (row.admin_up || row.observed_carrier))) { return false; }
    if (row.health == ResourceHealth::healthy) {
        return row.resolution == ResolutionOutcome::resolved && !row.resolution_reason &&
            row.availability == Availability::available && !row.status_reason && row.last_progress_age_ns &&
            (ethernet ? row.admin_up && row.observed_carrier && to_wire(*row.observed_carrier) :
             uart && row.node_present == true);
    }
    if (row.required || snapshot.lifecycle != RuntimeLifecycle::degraded || row.admin_up || row.observed_carrier ||
        row.availability == Availability::not_applicable || row.health == ResourceHealth::not_applicable ||
        row.node_present == true ||
        (uart && row.node_present.has_value() != (row.status_reason == ResourceErrorCode::resource_not_found))) { return false; }
    if (row.resolution == ResolutionOutcome::unresolved) {
        const auto reason = row.resolution_reason;
        return (reason == ResourceErrorCode::adapter_not_supported || reason == ResourceErrorCode::resource_not_found ||
                reason == ResourceErrorCode::resource_ambiguous || reason == ResourceErrorCode::resource_unavailable) &&
            row.status_reason == reason && row.availability == Availability::unavailable &&
            row.health == ResourceHealth::not_started && !row.last_progress_age_ns;
    }
    if ((!ethernet && !uart) || row.resolution != ResolutionOutcome::resolved || row.resolution_reason) { return false; }
    return row.health == ResourceHealth::failed ? row.status_reason.has_value() :
        row.health == ResourceHealth::starting && !row.status_reason && !row.last_progress_age_ns;
}
bool record_valid(const ResourceRecord& record, const Snapshot& snapshot, bool production_uart) {
    using namespace domain;
    if (!key_valid(record.key) || !to_wire(record.resolution) || !to_wire(record.availability) || !to_wire(record.health) ||
        !reason_valid(record.resolution_reason) || !reason_valid(record.status_reason) ||
        record.observation_age_ns < snapshot.snapshot_age_ns ||
        (record.last_progress_age_ns && *record.last_progress_age_ns < record.observation_age_ns) ||
        (record.simulated_link && (record.key.kind != ResourceKind::ethernet || !to_wire(*record.simulated_link)))) { return false; }
    if (snapshot.production_ports) { return production_record_valid(record, snapshot, production_uart); }
    const bool ethernet = record.key.kind == ResourceKind::ethernet;
    const bool serial = record.key.kind == ResourceKind::rs485;
    const bool observed = record.admin_up || record.observed_carrier || record.node_present;
    if (snapshot.linux_observer && (ethernet || serial)) {
        if (record.simulated_link || record.last_progress_age_ns ||
            (ethernet && record.node_present) || (serial && (record.admin_up || record.observed_carrier))) { return false; }
        if (record.availability == Availability::available) {
            return record.resolution == ResolutionOutcome::resolved && !record.resolution_reason && !record.status_reason &&
                record.health == ResourceHealth::not_started &&
                (ethernet ? record.admin_up && record.observed_carrier && to_wire(*record.observed_carrier) :
                            record.node_present == true);
        }
        if (record.availability != Availability::unavailable || record.health != ResourceHealth::not_started ||
            record.admin_up || record.observed_carrier || record.node_present == true ||
            (record.status_reason != ResourceErrorCode::resource_not_found &&
             record.status_reason != ResourceErrorCode::resource_unavailable)) { return false; }
        return record.resolution == ResolutionOutcome::resolved ? !record.resolution_reason :
            record.resolution == ResolutionOutcome::unresolved && !record.required && record.resolution_reason == record.status_reason;
    }
    if (observed || (snapshot.linux_observer && record.resolution != ResolutionOutcome::not_declared)) { return false; }
    if (record.resolution == ResolutionOutcome::not_declared) {
        return record.key.kind != ResourceKind::rs485 && record.key.kind != ResourceKind::ethernet && !record.required &&
            !record.resolution_reason && record.availability == Availability::not_applicable &&
            record.health == ResourceHealth::not_applicable && !record.status_reason && !record.last_progress_age_ns && !record.simulated_link;
    }
    if (record.availability == Availability::not_applicable || record.health == ResourceHealth::not_applicable) { return false; }
    if (record.resolution == ResolutionOutcome::unresolved) {
        const auto reason = record.resolution_reason;
        if (record.required || (reason != ResourceErrorCode::adapter_not_supported && reason != ResourceErrorCode::resource_not_found &&
            reason != ResourceErrorCode::resource_ambiguous && reason != ResourceErrorCode::resource_unavailable) ||
            record.availability != Availability::unavailable || record.status_reason != reason || record.last_progress_age_ns ||
            record.simulated_link || (record.health != ResourceHealth::not_started && record.health != ResourceHealth::failed &&
                                     record.health != ResourceHealth::stopped)) { return false; }
    } else if (record.resolution_reason || (record.key.kind != ResourceKind::rs485 && record.key.kind != ResourceKind::ethernet)) {
        return false; // Current lab-only domain can resolve physical ports only.
    }
    if (record.health == ResourceHealth::healthy &&
        (record.availability != Availability::available || !record.last_progress_age_ns || record.status_reason)) { return false; }
    if ((record.health == ResourceHealth::failed || record.health == ResourceHealth::degraded) && !record.status_reason) { return false; }
    if ((record.health == ResourceHealth::starting || record.health == ResourceHealth::not_started) && record.last_progress_age_ns) { return false; }
    if ((snapshot.lifecycle == RuntimeLifecycle::running || snapshot.lifecycle == RuntimeLifecycle::degraded) &&
        (record.required || snapshot.lifecycle == RuntimeLifecycle::running) && record.health != ResourceHealth::healthy) { return false; }
    return snapshot.lifecycle != RuntimeLifecycle::stopped || record.health == ResourceHealth::stopped;
}
}
bool snapshot_valid(const Snapshot& snapshot, bool production_uart) {
    if (!view_valid(snapshot.view) || !identifier(snapshot.profile_id) || snapshot.profile_revision == 0 ||
        snapshot.profile_schema_version != 1 || snapshot.status_revision == 0 || !to_wire(snapshot.lifecycle) ||
        snapshot.snapshot_age_ns < limits::age_guard_ns || snapshot.snapshot_max_age_ns != limits::snapshot_max_age_ns ||
        snapshot.resource_max_age_ns < limits::min_resource_max_age_ns || snapshot.resource_max_age_ns > limits::max_ttl_ns ||
        snapshot.resources.size() > limits::resources) { return false; }
    if (snapshot.linux_observer && snapshot.production_ports) { return false; }
    if (snapshot.linux_observer || snapshot.production_ports) {
        if (snapshot.provenance != LabState{false, false, false} ||
            (snapshot.lifecycle != domain::RuntimeLifecycle::running &&
             snapshot.lifecycle != domain::RuntimeLifecycle::degraded)) { return false; }
    } else if (!lab_valid(snapshot.provenance)) { return false; }
    std::array<std::size_t, 7> counts{};
    for (std::size_t i = 0; i < snapshot.resources.size(); ++i) {
        const auto& record = snapshot.resources[i];
        if (!record_valid(record, snapshot, production_uart)) { return false; }
        const auto number = to_wire(record.key.kind);
        ++counts[static_cast<std::size_t>(*number - 1)];
        for (std::size_t j = 0; j < i; ++j) {
            const auto& other = snapshot.resources[j];
            if (record.key == other.key || (!record.key.id.empty() && record.key.id == other.key.id)) { return false; }
        }
    }
    // Profile schema v1 always declares the five singleton peripherals, even
    // when not present. Port inventory is variable and never inferred by index.
    if (snapshot.production_ports) {
        return counts[0] <= 64 && counts[1] <= 64 && std::any_of(snapshot.resources.begin(), snapshot.resources.end(),
            [](const auto& resource) { return resource.key.kind == domain::ResourceKind::ethernet && resource.required; });
    }
    return counts[0] <= 64 && counts[1] <= 64 &&
        std::all_of(counts.begin() + 2, counts.end(), [](auto count) { return count == 1; });
}
bool service_valid(const ServiceStatus& status) {
    return to_wire(status.lifecycle) && lab_valid(status.provenance) && failure_valid(status.failure) && failure_valid(status.cleanup_failure);
}
}  // namespace detail
const char* error_reason(const ErrorPayload& error) noexcept {
    switch (error.code) {
        case ErrorCode::bad_request: return "bad_request";
        case ErrorCode::unsupported_operation: return "unsupported_operation";
        case ErrorCode::unsupported_version: return "unsupported_version";
        case ErrorCode::unsupported_feature: return "unsupported_feature";
        case ErrorCode::clock_domain_mismatch: return "clock_domain_mismatch";
        case ErrorCode::deadline_expired: return "deadline_expired";
        case ErrorCode::server_changed: return "server_changed";
        case ErrorCode::view_changed: return "view_changed";
        case ErrorCode::view_unavailable: return "view_unavailable";
        case ErrorCode::busy: return "busy";
        case ErrorCode::resource_limit: return "resource_limit";
        case ErrorCode::forbidden: return "forbidden";
        case ErrorCode::shutting_down: return "shutting_down";
        case ErrorCode::internal: return "internal";
        case ErrorCode::unspecified: break;
    }
    return "unknown_error";
}
std::optional<CodecError> detail::validate_payload(const Header& h, const Payload& payload, Channel channel) noexcept {
    if (channel != Channel::rpc_request && channel != Channel::rpc_reply && channel != Channel::status_feed) {
        return CodecError::invalid_message;
    }
    const bool request = channel == Channel::rpc_request, event = channel == Channel::status_feed;
    const auto kind = request ? MessageKind::request : event ? MessageKind::status_event : MessageKind::reply;
    const bool hello = std::holds_alternative<HelloRequest>(payload) || std::holds_alternative<HelloReply>(payload);
    const bool snapshot = std::holds_alternative<Snapshot>(payload);
    const auto* error = std::get_if<ErrorPayload>(&payload);
    if (h.major != 1 || (hello && h.minor != 0) || (event && h.minor != 0)) { return CodecError::unsupported_version; }
    if (h.kind != kind || h.sampled_ns < 0 || !detail::nonzero(h.host_boot) || !detail::clock_valid(h.clock)) {
        return CodecError::invalid_message;
    }
    for (const auto* id : {&h.request_id, &h.client_instance, &h.expected_server, &h.server_instance}) {
        if (*id && !detail::nonzero(**id)) { return CodecError::invalid_message; }
    }
    if (event) {
        if (h.request_id || h.client_instance || h.expected_server || h.deadline_ns || !h.server_instance ||
            !h.sequence || *h.sequence == 0 || (!snapshot && !std::holds_alternative<ViewUnavailable>(payload))) {
            return CodecError::invalid_message;
        }
    } else {
        if (!h.request_id || !h.client_instance || !h.deadline_ns || *h.deadline_ns < 0) { return CodecError::invalid_message; }
        if (request) {
            if (h.server_instance || h.sequence || (hello ? h.expected_server.has_value() : !h.expected_server) ||
                (check_deadline(h.sampled_ns, *h.deadline_ns, h.sampled_ns).has_value())) { return CodecError::invalid_message; }
        } else if (!h.server_instance || h.expected_server || (snapshot ? !h.sequence || *h.sequence == 0 : h.sequence.has_value())) {
            return CodecError::invalid_message;
        }
    }
    if (const auto* body = std::get_if<HelloRequest>(&payload)) {
        if (!request) { return CodecError::invalid_message; } return validate_offer(*body);
    }
    if (const auto* body = std::get_if<HelloReply>(&payload)) {
        if (request || event) { return CodecError::invalid_message; } return validate_hello_reply(*body);
    }
    if (const auto* body = std::get_if<GetSnapshot>(&payload)) {
        if (!request || (body->expected_view && !detail::view_valid(*body->expected_view))) { return CodecError::invalid_message; }
        return std::nullopt;
    }
    if (std::holds_alternative<GetServiceStatus>(payload)) { return request ? std::nullopt : std::optional{CodecError::invalid_message}; }
    if (std::holds_alternative<GetTelemetrySnapshot>(payload)) {
        return request && h.minor >= 1 ? std::nullopt : std::optional{CodecError::invalid_message};
    }
    if (const auto* body = std::get_if<TelemetrySnapshot>(&payload)) {
        return !request && !event && h.minor >= 1 &&
            telemetry_fresh_at(*body, domain::MonotonicTime{std::chrono::nanoseconds{h.sampled_ns}})
            ? std::nullopt : std::optional{CodecError::invalid_message};
    }
    if (const auto* body = std::get_if<Snapshot>(&payload)) {
        return !request && (!body->linux_observer || h.minor >= 2) &&
            (!body->production_ports || h.minor >= 3) && detail::snapshot_valid(*body, h.minor >= 4)
            ? std::nullopt : std::optional{CodecError::invalid_message};
    }
    if (const auto* body = std::get_if<ServiceStatus>(&payload)) {
        return !request && !event && detail::service_valid(*body) ? std::nullopt : std::optional{CodecError::invalid_message};
    }
    if (const auto* body = std::get_if<ViewUnavailable>(&payload)) {
        const bool known = body->reason == ErrorCode::view_unavailable || body->reason == ErrorCode::resource_limit ||
            body->reason == ErrorCode::internal || body->reason == ErrorCode::shutting_down || body->reason == ErrorCode::clock_domain_mismatch;
        return event && known ? std::nullopt : std::optional{CodecError::invalid_message};
    }
    if (error) {
        const auto code = static_cast<int>(error->code);
        const bool known = code >= 1 && code <= 14 && error->opaque_code == 0;
        const bool opaque = error->code == ErrorCode::unspecified && error->opaque_code > 14 && error->opaque_code <= 2147483647U;
        return !request && !event && (known || opaque) ? std::nullopt : std::optional{CodecError::invalid_message};
    }
    return CodecError::invalid_message;
}
std::optional<CodecError> validate_message(const Message& message, Channel channel) noexcept {
    return detail::validate_payload(message.header, message.payload, channel);
}

bool telemetry_fresh_at(const TelemetrySnapshot& snapshot, domain::MonotonicTime now) noexcept {
    using namespace std::chrono_literals;
    const auto& c = snapshot.capture;
    if (!c.scope.runtime_epoch.valid() || !c.scope.site_revision || !c.sequence || c.captured_at < domain::MonotonicTime{} ||
        c.max_age <= 0ns || c.max_age > 5s || c.max_skew < 0ns || c.max_skew > 5s ||
        c.captured_at > now || now - c.captured_at >= c.max_age) { return false; }
    const auto valid_field = [&](const northbound::EvnField& field) {
        const auto q = static_cast<unsigned>(field.quality);
        if (q == 8 || q > 9 || (q == 1) != field.value.has_value() ||
            (field.value && (!std::isfinite(*field.value) || !field.oldest_sample_at)) ||
            field.oldest_sample_at.has_value() != field.newest_sample_at.has_value()) { return false; }
        return !field.oldest_sample_at || (*field.oldest_sample_at >= domain::MonotonicTime{} &&
            *field.oldest_sample_at <= *field.newest_sample_at && *field.newest_sample_at <= c.captured_at);
    };
    return std::all_of(snapshot.fields.begin(), snapshot.fields.end(), valid_field) && valid_field(snapshot.limit_applied_kw);
}
Result<ReceiveAssessment> assess_received(const Message& message, Channel channel, const ReceiveContext& context) noexcept {
    if (const auto error = validate_message(message, channel)) { return detail::fail<ReceiveAssessment>(*error); }
    const auto& h = message.header;
    if (context.now_ns < 0) { return detail::fail<ReceiveAssessment>(CodecError::invalid_message); }
    const bool hello = std::holds_alternative<HelloRequest>(message.payload) || std::holds_alternative<HelloReply>(message.payload);
    if (channel == Channel::rpc_reply) {
        if (!context.pending || h.request_id != context.pending->request_id || h.client_instance != context.pending->client_instance ||
            h.deadline_ns != context.pending->deadline_ns) { return detail::fail<ReceiveAssessment>(CodecError::correlation_mismatch); }
        if (context.now_ns >= context.pending->deadline_ns) { return detail::fail<ReceiveAssessment>(CodecError::deadline_expired); }
        const auto query = context.pending->operation;
        if (query != Query::hello && query != Query::snapshot && query != Query::service_status && query != Query::telemetry_snapshot) {
            return detail::fail<ReceiveAssessment>(CodecError::correlation_mismatch);
        }
        if (query == Query::hello && h.minor != 0) { return detail::fail<ReceiveAssessment>(CodecError::unsupported_version); }
        if (!std::holds_alternative<ErrorPayload>(message.payload) &&
            !((query == Query::hello && std::holds_alternative<HelloReply>(message.payload)) ||
              (query == Query::snapshot && std::holds_alternative<Snapshot>(message.payload)) ||
              (query == Query::service_status && std::holds_alternative<ServiceStatus>(message.payload)) ||
              (query == Query::telemetry_snapshot && std::holds_alternative<TelemetrySnapshot>(message.payload)))) {
            return detail::fail<ReceiveAssessment>(CodecError::correlation_mismatch);
        }
    }
    const bool hello_attempt = channel == Channel::rpc_reply && context.pending && context.pending->operation == Query::hello;
    if (channel != Channel::rpc_request && ((!hello_attempt && !context.server_instance) ||
        (context.server_instance && h.server_instance != context.server_instance))) {
        return detail::fail<ReceiveAssessment>(CodecError::server_changed);
    }
    if (std::holds_alternative<ErrorPayload>(message.payload)) { return {ReceiveAssessment{true, std::nullopt}, std::nullopt}; }
    if (!detail::nonzero(context.host_boot) || !detail::clock_valid(context.clock) || h.host_boot != context.host_boot ||
        h.clock != context.clock || (h.clock.mode == ClockMode::host_boot_only && !context.allow_host_boot_only)) {
        return detail::fail<ReceiveAssessment>(CodecError::clock_mismatch);
    }
    if (h.sampled_ns > context.now_ns) { return detail::fail<ReceiveAssessment>(CodecError::invalid_message); }
    if (channel == Channel::rpc_request) {
        if (const auto error = check_deadline(h.sampled_ns, *h.deadline_ns, context.now_ns)) { return detail::fail<ReceiveAssessment>(*error); }
        if (!hello && (!context.server_instance || h.expected_server != context.server_instance)) {
            return detail::fail<ReceiveAssessment>(CodecError::server_changed);
        }
    }
    if (channel != Channel::status_feed && !hello && h.minor != context.rpc_minor) {
        return detail::fail<ReceiveAssessment>(CodecError::unsupported_version);
    }
    if (const auto* request = std::get_if<GetSnapshot>(&message.payload)) {
        if (request->expected_view && context.expected_view && request->expected_view != context.expected_view) {
            return detail::fail<ReceiveAssessment>(CodecError::view_changed);
        }
    }
    ReceiveAssessment assessment;
    if (const auto* telemetry = std::get_if<TelemetrySnapshot>(&message.payload);
        telemetry && !telemetry_fresh_at(*telemetry, domain::MonotonicTime{std::chrono::nanoseconds{context.now_ns}})) {
        return detail::fail<ReceiveAssessment>(CodecError::deadline_expired);
    }
    if (const auto* snapshot = std::get_if<Snapshot>(&message.payload)) {
        if (context.expected_view && snapshot->view != *context.expected_view) { return detail::fail<ReceiveAssessment>(CodecError::view_changed); }
        const auto age = effective_age(snapshot->snapshot_age_ns, h.sampled_ns, context.now_ns);
        if (!age.successful()) { return detail::fail<ReceiveAssessment>(*age.error); }
        assessment.snapshot_effective_age_ns = age.value;
        for (const auto& resource : snapshot->resources) {
            const auto observation = effective_age(resource.observation_age_ns, h.sampled_ns, context.now_ns);
            if (!observation.successful()) { return detail::fail<ReceiveAssessment>(*observation.error); }
            if (resource.last_progress_age_ns) {
                const auto progress = effective_age(*resource.last_progress_age_ns, h.sampled_ns, context.now_ns);
                if (!progress.successful()) { return detail::fail<ReceiveAssessment>(*progress.error); }
            }
        }
    }
    return {assessment, std::nullopt};
}
}  // namespace sbk::edge::ipc
