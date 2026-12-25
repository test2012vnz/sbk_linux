#include <sbk_edge/ipc/codec.hpp>
#include "encode_frame.hpp"
#include "internal.hpp"
#include "../internal/header_codec.hpp"
#include "wire_budget.hpp"
#include "runtime_read/v1/runtime_read.pb.h"

#include <google/protobuf/io/coded_stream.h>
#include <bit>
#include <cstring>
#include <limits>
#include <new>
#include <type_traits>

namespace sbk::edge::ipc {
namespace {
namespace wc = common::v1;
namespace wr = runtime_read::v1;
using detail::Invalid;
using detail::need;
using detail::time_value;
using detail::bytes_value;
using detail::bytes_string;
using detail::write_header;
using detail::read_header;
template<class T> T domain_enum(int value) {
    const auto decoded = detail::from_wire<T>(value);
    need(decoded.has_value());
    return *decoded;
}

void write_key(const domain::ResourceKey& key, wr::ResourceKey& out) {
    out.set_kind(static_cast<wr::ResourceKind>(*detail::to_wire(key.kind))); out.set_id(key.id);
}
domain::ResourceKey read_key(const wr::ResourceKey& in) {
    need(in.has_kind() && in.has_id()); return {domain_enum<domain::ResourceKind>(in.kind()), in.id()};
}
void write_view(const ViewIdentity& view, wr::ViewIdentity& out) {
    out.set_runtime_epoch(bytes_string(view.epoch)); out.set_generation(view.generation); out.set_profile_hash(bytes_string(view.profile_hash));
}
ViewIdentity read_view(const wr::ViewIdentity& in) {
    need(in.has_runtime_epoch() && in.has_generation() && in.has_profile_hash());
    return {bytes_value<16>(in.runtime_epoch()), in.generation(), bytes_value<32>(in.profile_hash())};
}
void write_record(const ResourceRecord& in, wr::ResourceRecord& out) {
    write_key(in.key, *out.mutable_key()); out.set_required(in.required);
    out.set_resolution(static_cast<wr::Resolution>(*detail::to_wire(in.resolution)));
    if (in.resolution_reason) { out.set_resolution_reason(static_cast<wr::ResourceReason>(*detail::to_wire(*in.resolution_reason))); }
    out.set_availability(static_cast<wr::Availability>(*detail::to_wire(in.availability)));
    out.set_health(static_cast<wr::Health>(*detail::to_wire(in.health)));
    if (in.status_reason) { out.set_status_reason(static_cast<wr::ResourceReason>(*detail::to_wire(*in.status_reason))); }
    out.set_observation_age_ns(static_cast<std::uint64_t>(in.observation_age_ns));
    if (in.last_progress_age_ns) { out.set_last_progress_age_ns(static_cast<std::uint64_t>(*in.last_progress_age_ns)); }
    if (in.simulated_link) { out.set_simulated_link(static_cast<wr::LinkState>(*detail::to_wire(*in.simulated_link))); }
    if (in.admin_up) { out.set_admin_up(*in.admin_up); }
    if (in.observed_carrier) { out.set_observed_carrier(static_cast<wr::LinkState>(*detail::to_wire(*in.observed_carrier))); }
    if (in.node_present) { out.set_node_present(*in.node_present); }
}
ResourceRecord read_record(const wr::ResourceRecord& in) {
    need(in.has_key() && in.has_required() && in.has_resolution() && in.has_availability() && in.has_health() && in.has_observation_age_ns());
    ResourceRecord out; out.key = read_key(in.key()); out.required = in.required();
    out.resolution = domain_enum<domain::ResolutionOutcome>(in.resolution());
    if (in.has_resolution_reason()) { out.resolution_reason = domain_enum<domain::ResourceErrorCode>(in.resolution_reason()); }
    out.availability = domain_enum<domain::Availability>(in.availability()); out.health = domain_enum<domain::ResourceHealth>(in.health());
    if (in.has_status_reason()) { out.status_reason = domain_enum<domain::ResourceErrorCode>(in.status_reason()); }
    out.observation_age_ns = time_value(in.observation_age_ns());
    if (in.has_last_progress_age_ns()) { out.last_progress_age_ns = time_value(in.last_progress_age_ns()); }
    if (in.has_simulated_link()) { out.simulated_link = domain_enum<domain::LinkState>(in.simulated_link()); }
    if (in.has_admin_up()) { out.admin_up = in.admin_up(); }
    if (in.has_observed_carrier()) { out.observed_carrier = domain_enum<domain::LinkState>(in.observed_carrier()); }
    if (in.has_node_present()) { out.node_present = in.node_present(); }
    return out;
}
void write_snapshot(const Snapshot& in, wr::Snapshot& out) {
    write_view(in.view, *out.mutable_view()); out.set_profile_id(in.profile_id); out.set_profile_revision(in.profile_revision);
    out.set_profile_schema_version(in.profile_schema_version); out.set_status_revision(in.status_revision);
    out.set_lifecycle(static_cast<wr::Lifecycle>(*detail::to_wire(in.lifecycle)));
    out.set_snapshot_age_ns(static_cast<std::uint64_t>(in.snapshot_age_ns));
    out.set_snapshot_max_age_ns(static_cast<std::uint64_t>(in.snapshot_max_age_ns));
    out.set_resource_max_age_ns(static_cast<std::uint64_t>(in.resource_max_age_ns));
    std::array<const ResourceRecord*, limits::resources> sorted{};
    for (std::size_t i = 0; i < in.resources.size(); ++i) { sorted[i] = &in.resources[i]; }
    const auto end = sorted.begin() + static_cast<std::ptrdiff_t>(in.resources.size());
    std::sort(sorted.begin(), end, [](const auto* a, const auto* b) {
        const auto a_kind = *detail::to_wire(a->key.kind), b_kind = *detail::to_wire(b->key.kind);
        return a_kind == b_kind ? a->key.id < b->key.id : a_kind < b_kind;
    });
    for (auto it = sorted.begin(); it != end; ++it) { write_record(**it, *out.add_resources()); }
    out.set_simulated(in.provenance.simulated); out.set_resources_verified(in.provenance.resources_verified);
    out.set_ready_for_control(in.provenance.ready_for_control);
    if (in.linux_observer) { out.set_linux_observer(true); }
    if (in.production_ports) { out.set_production_ports(true); }
}
Snapshot read_snapshot(const wr::Snapshot& in) {
    need(in.has_view() && in.has_profile_id() && in.has_profile_revision() && in.has_profile_schema_version() &&
         in.has_status_revision() && in.has_lifecycle() && in.has_snapshot_age_ns() && in.has_snapshot_max_age_ns() &&
         in.has_resource_max_age_ns() && in.has_simulated() && in.has_resources_verified() && in.has_ready_for_control());
    need(in.resources_size() <= static_cast<int>(limits::resources));
    Snapshot out; out.view = read_view(in.view()); out.profile_id = in.profile_id(); out.profile_revision = in.profile_revision();
    out.profile_schema_version = in.profile_schema_version(); out.status_revision = in.status_revision();
    out.lifecycle = domain_enum<domain::RuntimeLifecycle>(in.lifecycle()); out.snapshot_age_ns = time_value(in.snapshot_age_ns());
    out.snapshot_max_age_ns = time_value(in.snapshot_max_age_ns()); out.resource_max_age_ns = time_value(in.resource_max_age_ns());
    out.provenance = {in.simulated(), in.resources_verified(), in.ready_for_control()};
    need(!in.has_linux_observer() || in.linux_observer());
    out.linux_observer = in.linux_observer();
    need(!in.has_production_ports() || in.production_ports());
    out.production_ports = in.production_ports();
    out.resources.reserve(static_cast<std::size_t>(in.resources_size()));
    for (const auto& resource : in.resources()) { out.resources.push_back(read_record(resource)); }
    return out;
}
void write_failure(const RuntimeFailure& in, wr::RuntimeFailure& out) {
    out.set_code(static_cast<wr::RuntimeError>(in.code));
    if (in.resource) { write_key(*in.resource, *out.mutable_resource()); }
    if (in.detail) { out.set_detail(static_cast<wr::ResourceReason>(*detail::to_wire(*in.detail))); }
}
RuntimeFailure read_failure(const wr::RuntimeFailure& in) {
    need(in.has_code() && in.code() >= wr::INVALID_STATE && in.code() <= wr::INVALID_DEPENDENCIES);
    RuntimeFailure out; out.code = static_cast<FailureCode>(in.code());
    if (in.has_resource()) { out.resource = read_key(in.resource()); }
    if (in.has_detail()) { out.detail = domain_enum<domain::ResourceErrorCode>(in.detail()); }
    return out;
}

void write_telemetry_field(const northbound::EvnField& in, wr::EvnTelemetryField& out) {
    out.set_quality(static_cast<std::uint32_t>(in.quality));
    if (in.value) { out.set_float32_bits(std::bit_cast<std::uint32_t>(*in.value)); }
    if (in.oldest_sample_at) {
        out.set_oldest_sample_ns(static_cast<std::uint64_t>(in.oldest_sample_at->time_since_epoch().count()));
        out.set_newest_sample_ns(static_cast<std::uint64_t>(in.newest_sample_at->time_since_epoch().count()));
    }
}
northbound::EvnField read_telemetry_field(const wr::EvnTelemetryField& in) {
    need(in.has_quality() && in.quality() <= 9 && in.quality() != 8 &&
         in.has_oldest_sample_ns() == in.has_newest_sample_ns());
    northbound::EvnField field{};
    field.quality = static_cast<domain::PointQuality>(in.quality());
    if (in.has_float32_bits()) { field.value = std::bit_cast<float>(in.float32_bits()); }
    if (in.has_oldest_sample_ns()) {
        field.oldest_sample_at = domain::MonotonicTime{std::chrono::nanoseconds{time_value(in.oldest_sample_ns())}};
        field.newest_sample_at = domain::MonotonicTime{std::chrono::nanoseconds{time_value(in.newest_sample_ns())}};
    }
    return field;
}
void write_telemetry(const TelemetrySnapshot& in, wr::TelemetrySnapshot& out) {
    const auto& c = in.capture;
    const auto ns = [](auto elapsed) { return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count()); };
    out.set_runtime_epoch(bytes_string(c.scope.runtime_epoch.bytes));
    out.set_site_revision(c.scope.site_revision);
    out.set_sequence(c.sequence);
    out.set_captured_ns(ns(c.captured_at.time_since_epoch()));
    out.set_max_age_ns(ns(c.max_age));
    out.set_max_skew_ns(ns(c.max_skew));
    for (const auto& field : in.fields) { write_telemetry_field(field, *out.add_fields()); }
    write_telemetry_field(in.limit_applied_kw, *out.mutable_limit());
    out.set_enable_applied(in.enable_applied);
    out.set_device_status_fault(in.device_status_fault);
}
TelemetrySnapshot read_telemetry(const wr::TelemetrySnapshot& in) {
    need(in.has_runtime_epoch() && in.has_site_revision() && in.has_sequence() && in.has_captured_ns() &&
        in.has_max_age_ns() && in.has_max_skew_ns() && in.has_limit() && in.has_enable_applied() &&
        in.has_device_status_fault() && in.fields_size() == static_cast<int>(northbound::evn_metric_count));
    TelemetrySnapshot out{};
    out.capture = {{{bytes_value<16>(in.runtime_epoch())}, in.site_revision()}, in.sequence(),
        domain::MonotonicTime{std::chrono::nanoseconds{time_value(in.captured_ns())}},
        std::chrono::nanoseconds{time_value(in.max_age_ns())}, std::chrono::nanoseconds{time_value(in.max_skew_ns())}};
    for (std::size_t i = 0; i < out.fields.size(); ++i) { out.fields[i] = read_telemetry_field(in.fields(static_cast<int>(i))); }
    out.limit_applied_kw = read_telemetry_field(in.limit());
    out.enable_applied = in.enable_applied();
    out.device_status_fault = in.device_status_fault();
    return out;
}
wr::Envelope write_message(const Header& header, const Payload& payload) {
    wr::Envelope out; write_header(header, *out.mutable_header());
    std::visit([&out](const auto& body) {
        using T = std::decay_t<decltype(body)>;
        if constexpr (std::is_same_v<T, HelloRequest>) {
            auto& to = *out.mutable_hello_request(); to.set_min_minor(body.min_minor); to.set_max_minor(body.max_minor);
            for (const auto& id : body.supported_features) { to.add_supported_features(id); }
            for (const auto& id : body.required_features) { to.add_required_features(id); }
            auto& frame = *to.mutable_limits(); frame.set_request_bytes(body.frame_limits.request_bytes);
            frame.set_reply_bytes(body.frame_limits.reply_bytes); frame.set_status_bytes(body.frame_limits.status_bytes);
        } else if constexpr (std::is_same_v<T, HelloReply>) {
            auto& to = *out.mutable_hello_reply(); to.set_selected_minor(body.selected_minor);
            for (const auto& id : body.selected_features) { to.add_selected_features(id); }
            to.set_feed_major(body.feed_major); to.set_feed_minor(body.feed_minor); to.set_feed_profile(body.feed_profile); to.set_build_id(body.build_id);
            auto& frame = *to.mutable_limits(); frame.set_request_bytes(body.frame_limits.request_bytes);
            frame.set_reply_bytes(body.frame_limits.reply_bytes); frame.set_status_bytes(body.frame_limits.status_bytes);
        } else if constexpr (std::is_same_v<T, GetSnapshot>) {
            auto& to = *out.mutable_get_snapshot(); if (body.expected_view) { write_view(*body.expected_view, *to.mutable_expected_view()); }
        } else if constexpr (std::is_same_v<T, GetServiceStatus>) { out.mutable_get_service_status(); }
        else if constexpr (std::is_same_v<T, GetTelemetrySnapshot>) { out.mutable_get_telemetry_snapshot(); }
        else if constexpr (std::is_same_v<T, TelemetrySnapshot>) { write_telemetry(body, *out.mutable_telemetry_snapshot()); }
        else if constexpr (std::is_same_v<T, Snapshot>) { write_snapshot(body, *out.mutable_snapshot()); }
        else if constexpr (std::is_same_v<T, ServiceStatus>) {
            auto& to = *out.mutable_service_status(); to.set_lifecycle(static_cast<wr::Lifecycle>(*detail::to_wire(body.lifecycle)));
            to.set_startup_finished(body.startup_finished); to.set_cleanup_complete(body.cleanup_complete);
            if (body.failure) { write_failure(*body.failure, *to.mutable_failure()); }
            if (body.cleanup_failure) { write_failure(*body.cleanup_failure, *to.mutable_cleanup_failure()); }
            to.set_simulated(body.provenance.simulated); to.set_resources_verified(body.provenance.resources_verified);
            to.set_ready_for_control(body.provenance.ready_for_control);
        } else if constexpr (std::is_same_v<T, ViewUnavailable>) {
            out.mutable_view_unavailable()->set_reason(static_cast<wc::ErrorCode>(body.reason));
        } else if constexpr (std::is_same_v<T, ErrorPayload>) {
            auto& to = *out.mutable_error();
            const auto code = body.opaque_code ? body.opaque_code : static_cast<std::uint32_t>(body.code);
            to.set_code(static_cast<wc::ErrorCode>(code)); to.set_reason(error_reason(body));
        }
    }, payload);
    return out;
}
Message read_message(const wr::Envelope& in) {
    need(in.has_header()); Message out; out.header = read_header(in.header());
    switch (in.payload_case()) {
        case wr::Envelope::kHelloRequest: {
            const auto& body = in.hello_request(); need(body.has_min_minor() && body.has_max_minor() && body.has_limits());
            const auto& frame = body.limits(); need(frame.has_request_bytes() && frame.has_reply_bytes() && frame.has_status_bytes());
            out.payload = HelloRequest{body.min_minor(), body.max_minor(), {body.supported_features().begin(), body.supported_features().end()},
                {body.required_features().begin(), body.required_features().end()},
                {frame.request_bytes(), frame.reply_bytes(), frame.status_bytes()}}; break;
        }
        case wr::Envelope::kHelloReply: {
            const auto& body = in.hello_reply();
            need(body.has_selected_minor() && body.has_feed_major() && body.has_feed_minor() && body.has_feed_profile() && body.has_limits() && body.has_build_id());
            const auto& frame = body.limits(); need(frame.has_request_bytes() && frame.has_reply_bytes() && frame.has_status_bytes());
            out.payload = HelloReply{body.selected_minor(), {body.selected_features().begin(), body.selected_features().end()},
                body.feed_major(), body.feed_minor(), body.feed_profile(), {frame.request_bytes(), frame.reply_bytes(), frame.status_bytes()}, body.build_id()}; break;
        }
        case wr::Envelope::kGetSnapshot: {
            GetSnapshot body; if (in.get_snapshot().has_expected_view()) { body.expected_view = read_view(in.get_snapshot().expected_view()); }
            out.payload = std::move(body); break;
        }
        case wr::Envelope::kGetServiceStatus: out.payload = GetServiceStatus{}; break;
        case wr::Envelope::kGetTelemetrySnapshot: out.payload = GetTelemetrySnapshot{}; break;
        case wr::Envelope::kTelemetrySnapshot: out.payload = read_telemetry(in.telemetry_snapshot()); break;
        case wr::Envelope::kSnapshot: out.payload = read_snapshot(in.snapshot()); break;
        case wr::Envelope::kServiceStatus: {
            const auto& body = in.service_status(); need(body.has_lifecycle() && body.has_startup_finished() && body.has_cleanup_complete() &&
                body.has_simulated() && body.has_resources_verified() && body.has_ready_for_control());
            ServiceStatus status; status.lifecycle = domain_enum<domain::RuntimeLifecycle>(body.lifecycle());
            status.startup_finished = body.startup_finished(); status.cleanup_complete = body.cleanup_complete();
            if (body.has_failure()) { status.failure = read_failure(body.failure()); }
            if (body.has_cleanup_failure()) { status.cleanup_failure = read_failure(body.cleanup_failure()); }
            status.provenance = {body.simulated(), body.resources_verified(), body.ready_for_control()}; out.payload = std::move(status); break;
        }
        case wr::Envelope::kViewUnavailable: {
            need(in.view_unavailable().has_reason()); out.payload = ViewUnavailable{static_cast<ErrorCode>(in.view_unavailable().reason())}; break;
        }
        case wr::Envelope::kError: {
            const auto& body = in.error(); need(body.has_code() && body.has_reason() && body.code() > 0);
            ErrorPayload error;
            if (body.code() <= wc::INTERNAL) { error.code = static_cast<ErrorCode>(body.code()); need(body.reason() == error_reason(error)); }
            else { error.opaque_code = static_cast<std::uint32_t>(body.code()); }
            out.payload = error; break;
        }
        case wr::Envelope::PAYLOAD_NOT_SET: need(false); break;
    }
    return out;
}
}
Result<std::size_t> encoded_size(const Message& message, Channel channel, const FrameLimits& effective_limits) noexcept {
    try {
        if (const auto e = validate_limits(effective_limits)) { return detail::fail<std::size_t>(*e); }
        if (const auto e = validate_message(message, channel)) { return detail::fail<std::size_t>(*e); }
        const auto size = write_message(message.header, message.payload).ByteSizeLong();
        const auto prefix = channel == Channel::status_feed ? sizeof(limits::status_prefix) : std::size_t{0};
        const auto cap = channel == Channel::rpc_request ? effective_limits.request_bytes :
            channel == Channel::status_feed ? effective_limits.status_bytes : effective_limits.reply_bytes;
        if (size > cap - prefix) { return detail::fail<std::size_t>(CodecError::resource_limit); }
        return {size + prefix, std::nullopt};
    } catch (const std::bad_alloc&) { return detail::fail<std::size_t>(CodecError::allocation_failed); }
    catch (...) { return detail::fail<std::size_t>(CodecError::invalid_message); }
}
Result<std::size_t> detail::encode_frame(const Header& header, const Payload& payload, Channel channel,
    const FrameLimits& effective_limits, void* context, AllocateFrame allocate) noexcept {
    try {
        if (const auto error = validate_limits(effective_limits)) { return detail::fail<std::size_t>(*error); }
        if (const auto error = validate_payload(header, payload, channel)) { return detail::fail<std::size_t>(*error); }
        const auto wire = write_message(header, payload);
        const auto size = wire.ByteSizeLong();
        const auto prefix = channel == Channel::status_feed ? sizeof(limits::status_prefix) : std::size_t{0};
        const auto cap = channel == Channel::rpc_request ? effective_limits.request_bytes :
            channel == Channel::status_feed ? effective_limits.status_bytes : effective_limits.reply_bytes;
        if (size > cap - prefix) { return detail::fail<std::size_t>(CodecError::resource_limit); }
        const auto output = allocate(context, size + prefix);
        if (output.size() < size + prefix) { return detail::fail<std::size_t>(CodecError::resource_limit); }
        if (prefix) { std::memcpy(output.data(), limits::status_prefix, prefix); }
        if (!wire.SerializeToArray(output.data() + prefix, static_cast<int>(size))) {
            return detail::fail<std::size_t>(CodecError::invalid_message);
        }
        return {size + prefix, std::nullopt};
    } catch (const std::bad_alloc&) { return detail::fail<std::size_t>(CodecError::allocation_failed); }
    catch (...) { return detail::fail<std::size_t>(CodecError::invalid_message); }
}
Result<std::size_t> encode_into(const Message& message, Channel channel, std::span<char> output, const FrameLimits& effective_limits) noexcept {
    return detail::encode_frame(message.header, message.payload, channel, effective_limits, &output,
        [](void* context, std::size_t) { return *static_cast<const std::span<char>*>(context); });
}
Result<std::string> encode(const Message& message, Channel channel, const FrameLimits& effective_limits) noexcept {
    std::string bytes;
    const auto result = detail::encode_frame(message.header, message.payload, channel, effective_limits, &bytes,
        [](void* context, std::size_t size) {
            auto& output = *static_cast<std::string*>(context);
            output.resize(size);
            return std::span{output.data(), output.size()};
        });
    if (result.error) { return detail::fail<std::string>(*result.error); }
    return {std::move(bytes), std::nullopt};
}
Result<Message> decode(std::string_view frame, Channel channel, const FrameLimits& effective_limits) noexcept {
    try {
        if (const auto error = validate_limits(effective_limits)) { return detail::fail<Message>(*error); }
        const auto cap = channel == Channel::rpc_request ? effective_limits.request_bytes :
            channel == Channel::status_feed ? effective_limits.status_bytes : effective_limits.reply_bytes;
        if (frame.size() > cap) { return detail::fail<Message>(CodecError::resource_limit); }
        if (channel == Channel::status_feed) {
            constexpr std::string_view prefix{limits::status_prefix, sizeof(limits::status_prefix)};
            if (!frame.starts_with(prefix)) { return detail::fail<Message>(CodecError::malformed_wire); }
            frame.remove_prefix(prefix.size());
        }
        if (frame.empty()) { return detail::fail<Message>(CodecError::malformed_wire); }
        detail::WireBudget budget;
        if (const auto error = detail::scan_wire(frame, *wr::Envelope::descriptor(), 1, budget)) { return detail::fail<Message>(*error); }
        wr::Envelope wire;
        google::protobuf::io::CodedInputStream input(reinterpret_cast<const std::uint8_t*>(frame.data()), static_cast<int>(frame.size()));
        input.SetRecursionLimit(limits::recursion); input.SetTotalBytesLimit(static_cast<int>(cap));
        if (!wire.ParseFromCodedStream(&input) || !input.ConsumedEntireMessage()) { return detail::fail<Message>(CodecError::malformed_wire); }
        auto message = read_message(wire);
        if (const auto error = validate_message(message, channel)) { return detail::fail<Message>(*error); }
        return {std::move(message), std::nullopt};
    } catch (const Invalid& invalid) { return detail::fail<Message>(invalid.error); }
    catch (const std::bad_alloc&) { return detail::fail<Message>(CodecError::allocation_failed); }
    catch (...) { return detail::fail<Message>(CodecError::malformed_wire); }
}
}  // namespace sbk::edge::ipc
