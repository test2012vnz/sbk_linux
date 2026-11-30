#include "fixture.hpp"

namespace sbk::edge::ipc::test {
TEST(IpcCodec, TelemetryMinorOneRoundTripAndAge) {
    using namespace std::chrono_literals;
    auto header = reply_header();
    header.minor = 1;
    header.sampled_ns = 1'000'000'000;
    header.deadline_ns = 3'000'000'000;
    const auto at = domain::MonotonicTime{} + 950ms;
    TelemetrySnapshot telemetry{};
    telemetry.capture = {{{uuid(7)}, 5}, 8, at, 500ms, 50ms};
    telemetry.fields[0] = {domain::PointQuality::good, -2.5F, at - 5ms, at};
    telemetry.fields[1].quality = domain::PointQuality::stale;
    Message reply{header, telemetry};
    const auto encoded = encode(reply, Channel::rpc_reply);
    ASSERT_TRUE(encoded.successful());
    EXPECT_LT(encoded.value->size(), 1024U);
    const auto decoded = decode(*encoded.value, Channel::rpc_reply);
    ASSERT_TRUE(decoded.successful());
    EXPECT_EQ(*decoded.value, reply);
    auto context = receiver(reply, Query::telemetry_snapshot);
    EXPECT_TRUE(assess_received(reply, Channel::rpc_reply, context).successful());
    context.now_ns = 1'450'000'000;
    EXPECT_EQ(assess_received(reply, Channel::rpc_reply, context).error, CodecError::deadline_expired);
    auto extra = wire(reply);
    extra.mutable_telemetry_snapshot()->add_fields()->set_quality(0);
    EXPECT_EQ(decode(extra.SerializeAsString(), Channel::rpc_reply).error, CodecError::resource_limit);
    reply.header.minor = 0;
    EXPECT_FALSE(encode(reply, Channel::rpc_reply).successful());
}
TEST(IpcCodec, EncodeIntoMatchesWireAndPreservesRejectedOutput) {
    struct Case { Message message; Channel channel; };
    for (const auto& item : {Case{request(), Channel::rpc_request}, Case{snapshot_reply(), Channel::rpc_reply},
                             Case{status_event(), Channel::status_feed}}) {
        const auto bytes = encode(item.message, item.channel); ASSERT_TRUE(bytes.successful()); const auto size = bytes.value->size();
        std::string output(size + 8, 'x'); const auto written = encode_into(item.message, item.channel, output); ASSERT_TRUE(written.successful());
        EXPECT_EQ(*written.value, size); EXPECT_EQ(output.substr(0, size), *bytes.value); EXPECT_EQ(output.substr(size), std::string(8, 'x'));
        output.assign(size - 1, 'x'); EXPECT_FALSE(encode_into(item.message, item.channel, output).successful()); EXPECT_EQ(output, std::string(size - 1, 'x'));
        output.assign(size + 8, 'x'); FrameLimits cap;
        if (item.channel == Channel::rpc_request) { cap.request_bytes = static_cast<std::uint32_t>(size - 1); }
        else if (item.channel == Channel::rpc_reply) { cap.reply_bytes = static_cast<std::uint32_t>(size - 1); }
        else { cap.status_bytes = static_cast<std::uint32_t>(size - 1); }
        EXPECT_FALSE(encode_into(item.message, item.channel, output, cap).successful()); EXPECT_EQ(output, std::string(size + 8, 'x'));
        auto invalid = item.message; invalid.header.host_boot.fill(0);
        EXPECT_FALSE(encode_into(invalid, item.channel, output).successful()); EXPECT_EQ(output, std::string(size + 8, 'x'));
    }
}
TEST(IpcCodec, FrozenRequestGoldenHasExplicitZeroAndStableTags) {
    const auto path = std::filesystem::path(SBK_EDGE_SOURCE_ROOT) / "tests/fixtures/ipc/v1/get-service-status.hex";
    std::ifstream file(path); ASSERT_TRUE(file.good());
    const std::string text{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
    const auto expected = hex_bytes(text);
    const auto encoded = encode(request(), Channel::rpc_request); ASSERT_TRUE(encoded.successful()); EXPECT_EQ(*encoded.value, expected);
    const auto decoded = decode(expected, Channel::rpc_request); ASSERT_TRUE(decoded.successful()); EXPECT_EQ(*decoded.value, request());
    const auto* descriptor = wr::Envelope::descriptor();
    EXPECT_EQ(descriptor->FindFieldByName("header")->number(), 1);
    EXPECT_EQ(descriptor->FindFieldByName("get_service_status")->number(), 20);
    EXPECT_EQ(wc::Header::descriptor()->FindFieldByName("protocol_minor")->number(), 2);
}
TEST(IpcCodec, BootstrapErrorAndStatusGoldenVectorsAreStable) {
    auto hello = request(); hello.header.expected_server.reset(); hello.payload = HelloRequest{};
    auto error = service_reply(); error.payload = ErrorPayload{ErrorCode::internal, 0};
    struct Case { const char* name; Message message; Channel channel; };
    for (const auto& item : {Case{"hello.hex", hello, Channel::rpc_request}, Case{"internal-error.hex", error, Channel::rpc_reply},
                            Case{"view-unavailable-status.hex", status_event(), Channel::status_feed}}) {
        const auto path = std::filesystem::path(SBK_EDGE_SOURCE_ROOT) / "tests/fixtures/ipc/v1" / item.name;
        std::ifstream file(path); ASSERT_TRUE(file.good());
        const std::string text{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
        const auto bytes = hex_bytes(text); auto encoded = encode(item.message, item.channel); ASSERT_TRUE(encoded.successful());
        EXPECT_EQ(encoded.value, bytes) << item.name;
        const auto decoded = decode(bytes, item.channel); ASSERT_TRUE(decoded.successful()) << item.name; EXPECT_EQ(*decoded.value, item.message);
    }
}
TEST(IpcCodec, MissingScalarIsRejectedWhileExplicitZeroIsPresent) {
    auto valid = wire(request(), Channel::rpc_request);
    ASSERT_TRUE(valid.header().has_protocol_minor()); EXPECT_EQ(valid.header().protocol_minor(), 0U);
    valid.mutable_header()->clear_protocol_minor();
    EXPECT_FALSE(decode(valid.SerializeAsString(), Channel::rpc_request).successful());
    valid = wire(request(), Channel::rpc_request); valid.mutable_header()->clear_sampled_mono_ns();
    EXPECT_FALSE(decode(valid.SerializeAsString(), Channel::rpc_request).successful());
    auto status = wire(service_reply()); status.mutable_service_status()->clear_startup_finished();
    EXPECT_FALSE(decode(status.SerializeAsString(), Channel::rpc_reply).successful());
}
TEST(IpcCodec, AllPayloadsRoundTripAndWrongChannelsFail) {
    auto hello = request(); hello.header.expected_server.reset(); hello.payload = HelloRequest{};
    auto hello_reply = service_reply(); HelloReply greeting; greeting.build_id = "test-build"; hello_reply.payload = greeting;
    auto get = request(); get.payload = GetSnapshot{snapshot().view};
    auto snap = snapshot_reply(); auto event = status_event();
    for (const auto& message : {request(), hello, get}) {
        auto bytes = encode(message, Channel::rpc_request); ASSERT_TRUE(bytes.successful());
        auto decoded = decode(*bytes.value, Channel::rpc_request); ASSERT_TRUE(decoded.successful()); EXPECT_EQ(*decoded.value, message);
        EXPECT_FALSE(encode(message, Channel::rpc_reply).successful());
    }
    auto error = service_reply(); error.payload = ErrorPayload{ErrorCode::internal, 0};
    for (const auto& message : {service_reply(), hello_reply, snap, error}) {
        auto bytes = encode(message, Channel::rpc_reply); ASSERT_TRUE(bytes.successful());
        auto decoded = decode(*bytes.value, Channel::rpc_reply); ASSERT_TRUE(decoded.successful()); EXPECT_EQ(*decoded.value, message);
    }
    auto bytes = encode(event, Channel::status_feed); ASSERT_TRUE(bytes.successful());
    auto decoded = decode(*bytes.value, Channel::status_feed); ASSERT_TRUE(decoded.successful()); EXPECT_EQ(*decoded.value, event);
    (*bytes.value)[sizeof(limits::status_prefix) - 1] = 'x';
    EXPECT_FALSE(decode(*bytes.value, Channel::status_feed).successful());
}
TEST(IpcCodec, EnumMappingDoesNotUseDomainOrdinal) {
    auto message = snapshot_reply(); const auto encoded = wire(message);
    const auto& port = encoded.snapshot().resources(0);
    EXPECT_EQ(port.key().kind(), wr::RS485); EXPECT_EQ(port.key().id(), "rs485_1");
    EXPECT_EQ(static_cast<int>(domain::ResourceKind::rs485), 0);
    EXPECT_EQ(port.health(), wr::HEALTHY);
    auto bad = encoded; bad.mutable_snapshot()->mutable_resources(0)->mutable_key()->set_kind(static_cast<wr::ResourceKind>(999));
    EXPECT_FALSE(decode(bad.SerializeAsString(), Channel::rpc_reply).successful());
    bad = encoded; bad.mutable_snapshot()->mutable_resources(0)->set_health(static_cast<wr::Health>(999));
    EXPECT_FALSE(decode(bad.SerializeAsString(), Channel::rpc_reply).successful());
    bad = encoded; bad.mutable_snapshot()->mutable_resources(0)->clear_required();
    EXPECT_FALSE(decode(bad.SerializeAsString(), Channel::rpc_reply).successful());
}
TEST(IpcCodec, OptionalUnknownFieldIsSkippedWithoutEnteringDomain) {
    auto encoded = encode(request(), Channel::rpc_request); ASSERT_TRUE(encoded.successful());
    const auto bytes = *encoded.value + block(127, "new-optional-field");
    const auto decoded = decode(bytes, Channel::rpc_request); ASSERT_TRUE(decoded.successful()); EXPECT_EQ(*decoded.value, request());
    auto encoded_again = encode(*decoded.value, Channel::rpc_request); ASSERT_TRUE(encoded_again.successful()); EXPECT_EQ(encoded_again.value, encoded.value);
    // A future oneof body must be rejected even when an older body is also set.
    EXPECT_FALSE(decode(*encoded.value + block(24, ""), Channel::rpc_request).successful());
}
TEST(IpcCodec, UnknownErrorsStayOpaqueAndPeerReasonIsNeverExported) {
    auto message = service_reply(); message.payload = ErrorPayload{ErrorCode::internal, 0}; auto data = wire(message);
    data.mutable_error()->set_code(static_cast<wc::ErrorCode>(900)); data.mutable_error()->set_reason("private-key-path");
    const auto decoded = decode(data.SerializeAsString(), Channel::rpc_reply); ASSERT_TRUE(decoded.successful());
    const auto& failure = std::get<ErrorPayload>(decoded.value->payload);
    EXPECT_EQ(failure.code, ErrorCode::unspecified); EXPECT_EQ(failure.opaque_code, 900U); EXPECT_STREQ(error_reason(failure), "unknown_error");
    data.mutable_error()->set_code(wc::INTERNAL);
    EXPECT_FALSE(decode(data.SerializeAsString(), Channel::rpc_reply).successful());
}
TEST(IpcCodec, DuplicateSingularOneofWrongWireAndBoolValuesAreRejected) {
    auto bytes = encode(request(), Channel::rpc_request); ASSERT_TRUE(bytes.successful());
    EXPECT_FALSE(decode(*bytes.value + block(20, ""), Channel::rpc_request).successful());
    auto data = wire(request(), Channel::rpc_request);
    auto duplicate_header = block(1, data.header().SerializeAsString() + std::string("\x10\x00", 2)) + block(20, "");
    EXPECT_FALSE(decode(duplicate_header, Channel::rpc_request).successful());
    EXPECT_FALSE(decode(std::string("\x08\x01", 2), Channel::rpc_request).successful()); // Header is a message, not varint.
    auto status = wire(service_reply());
    status.mutable_service_status()->clear_simulated();
    auto bad_bool = block(1, status.header().SerializeAsString()) + block(21, status.service_status().SerializeAsString() + std::string("\x30\x02", 2));
    EXPECT_FALSE(decode(bad_bool, Channel::rpc_reply).successful());
}
TEST(IpcCodec, OversizeFramesAndRepeatedAmplificationAreBoundedBeforeParse) {
    EXPECT_EQ(decode(std::string(limits::request_bytes + 1, '\0'), Channel::rpc_request).error, CodecError::resource_limit);
    EXPECT_EQ(decode(std::string(limits::reply_bytes + 1, '\0'), Channel::rpc_reply).error, CodecError::resource_limit);
    auto data = wire(snapshot_reply()); data.mutable_snapshot()->clear_resources();
    for (std::size_t i = 0; i <= limits::resources; ++i) { data.mutable_snapshot()->add_resources(); }
    EXPECT_EQ(decode(data.SerializeAsString(), Channel::rpc_reply).error, CodecError::resource_limit);
    auto hello = request(); hello.header.expected_server.reset(); hello.payload = HelloRequest{}; auto greeting = wire(hello, Channel::rpc_request);
    for (std::size_t i = 0; i <= limits::features; ++i) { greeting.mutable_hello_request()->add_supported_features(""); }
    EXPECT_EQ(decode(greeting.SerializeAsString(), Channel::rpc_request).error, CodecError::resource_limit);
    auto bytes = *encode(request(), Channel::rpc_request).value;
    for (std::size_t i = 0; i <= limits::unknown_fields; ++i) { bytes += varint(127U << 3U) + varint(0); }
    EXPECT_EQ(decode(bytes, Channel::rpc_request).error, CodecError::resource_limit);
}
TEST(IpcCodec, FrameBoundaryCountsPrefixAndUnknownBytes) {
    const auto fill = [](std::string base, std::size_t cap) {
        for (std::size_t payload = cap - base.size(); payload > 0; --payload) {
            auto candidate = base + block(127, std::string(payload, 'x'));
            if (candidate.size() == cap) { return candidate; }
        }
        throw std::runtime_error("Cannot fill frame");
    };
    const auto reply = fill(*encode(service_reply(), Channel::rpc_reply).value, limits::reply_bytes);
    EXPECT_TRUE(decode(reply, Channel::rpc_reply).successful());
    EXPECT_EQ(decode(reply + "x", Channel::rpc_reply).error, CodecError::resource_limit);
    const auto event = fill(*encode(status_event(), Channel::status_feed).value, limits::reply_bytes);
    EXPECT_TRUE(decode(event, Channel::status_feed).successful());
    EXPECT_EQ(decode(event + "x", Channel::status_feed).error, CodecError::resource_limit);
}
TEST(IpcCodec, MalformedVarintsGroupsAndTruncatedCorpusFailSafely) {
    for (const auto& bad : {std::string("\0", 1), std::string(11, static_cast<char>(0x80)), std::string("\x0b\x0c", 2),
                           std::string("\x0a\xff\xff\xff\xff\xff\xff\xff\xff\xff\x01", 11)}) {
        EXPECT_FALSE(decode(bad, Channel::rpc_request).successful());
    }
    const auto encoded = *encode(request(), Channel::rpc_request).value;
    for (std::size_t length = 0; length < encoded.size(); ++length) {
        EXPECT_FALSE(decode(std::string_view(encoded).substr(0, length), Channel::rpc_request).successful()) << length;
    }
    auto bad = wire(request(), Channel::rpc_request); bad.mutable_header()->set_sampled_mono_ns(std::numeric_limits<std::uint64_t>::max());
    EXPECT_FALSE(decode(bad.SerializeAsString(), Channel::rpc_request).successful());
}
TEST(IpcCodec, InvalidChannelAndUnknownProfileSchemaAreRejected) {
    EXPECT_FALSE(encode(service_reply(), static_cast<Channel>(999)).successful());
    auto data = wire(snapshot_reply()); data.mutable_snapshot()->set_profile_schema_version(2);
    EXPECT_FALSE(decode(data.SerializeAsString(), Channel::rpc_reply).successful());
    data = wire(snapshot_reply()); data.mutable_header()->set_protocol_major(2);
    EXPECT_EQ(decode(data.SerializeAsString(), Channel::rpc_reply).error, CodecError::unsupported_version);
}
TEST(IpcCodec, NegotiatedSmallerLimitsRejectFullSnapshotWithoutTruncation) {
    auto message = snapshot_reply(); auto full = encode(message, Channel::rpc_reply); ASSERT_TRUE(full.successful()); ASSERT_GT(full.value->size(), 128U);
    FrameLimits small; small.reply_bytes = 128;
    EXPECT_EQ(encode(message, Channel::rpc_reply, small).error, CodecError::resource_limit);
    EXPECT_EQ(decode(*full.value, Channel::rpc_reply, small).error, CodecError::resource_limit);
    small.reply_bytes = static_cast<std::uint32_t>(limits::reply_bytes + 1);
    EXPECT_EQ(encode(message, Channel::rpc_reply, small).error, CodecError::invalid_message);
}
}  // namespace sbk::edge::ipc::test
