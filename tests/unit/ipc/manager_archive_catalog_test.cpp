#include <sbk_edge/ipc/manager_config/client.hpp>
#include <sbk_edge/ipc/manager_config/codec.hpp>
#include <sbk_edge/ipc/manager_config/server.hpp>
#include <sbk_edge/ipc/query.hpp>
#include "manager_config/v1/manager_config.pb.h"
#include "support/durable_test_support.hpp"
#include <gtest/gtest.h>
#include <atomic>
#include <limits>
#include <stdexcept>

namespace {
using namespace sbk::edge;
namespace mc = ipc::manager_config;
namespace wire = mc::v1;
using namespace std::chrono_literals;
ipc::Uuid aid(std::uint8_t n) { ipc::Uuid value{}; value.back() = n; return value; }
mc::ArchiveCatalogData archive_data() {
    return {aid(1), 1, 50, 800, {9}, aid(2), 4660, 1, mc::ArchiveLineageMetadata{1, aid(3), mc::ArchiveOrigin::created, {}}};
}
ipc::Header archive_header(ipc::MessageKind kind) {
    ipc::Header h; h.kind = kind; h.request_id = aid(10); h.client_instance = aid(11); h.host_boot = aid(12);
    h.clock = {ipc::ClockMode::time_namespace, 5, 6}; h.sampled_ns = kind == ipc::MessageKind::request ? 100 : 200; h.deadline_ns = 1000;
    if (kind == ipc::MessageKind::request) { h.expected_server = aid(13); } else { h.server_instance = aid(13); }
    return h;
}
std::string archive_encoded(const mc::Payload& payload, ipc::MessageKind kind = ipc::MessageKind::reply) {
    mc::Message message{archive_header(kind), payload}; const auto size = mc::encoded_size(message, kind);
    if (!size.value) { return {}; }
    std::string result(*size.value, '\0');
    return mc::encode_into(message, kind, result).successful() ? result : std::string{};
}
wire::Envelope archive_wire() {
    wire::Envelope value;
    if (!value.ParseFromString(archive_encoded(mc::ArchiveCatalogReply{archive_data()}))) { throw std::runtime_error("archive_wire"); }
    return value;
}
void archive_varint(std::string& target, std::uint64_t n) {
    while (n >= 128) { target.push_back(static_cast<char>((n & 127U) | 128U)); n >>= 7; } target.push_back(static_cast<char>(n));
}
std::string raw_archive_body(wire::Envelope envelope, unsigned tag, std::string_view body) {
    envelope.clear_payload(); auto result = envelope.SerializeAsString(); archive_varint(result, (static_cast<std::uint64_t>(tag) << 3) | 2U);
    archive_varint(result, body.size()); result.append(body); return result;
}
TEST(ManagerArchiveCatalog, FeatureAndOuterTagsAreExplicitAndAdditive) {
    mc::HelloRequest hello; hello.supported = {std::string(mc::archive_catalog_v1)}; hello.required = hello.supported;
    EXPECT_FALSE(mc::negotiate(hello, "test"));
    const auto selected = mc::negotiate(hello, "test", {}, false, false, false, false, true);
    ASSERT_TRUE(selected); EXPECT_EQ(selected->features, hello.supported); EXPECT_EQ(selected->limits, hello.limits);
    EXPECT_EQ(mc::required_reply_feature(mc::ArchiveCatalogReply{archive_data()}), mc::archive_catalog_v1);
    EXPECT_EQ(wire::Envelope::descriptor()->FindFieldByName("archive_catalog_query")->number(), 60);
    EXPECT_EQ(wire::Envelope::descriptor()->FindFieldByName("archive_catalog_reply")->number(), 61);
    EXPECT_EQ(mc::Payload(mc::ArchiveCatalogQuery{mc::GetArchiveCatalog{}}).index(), 28U);
    EXPECT_EQ(mc::Payload(mc::ArchiveCatalogReply{archive_data()}).index(), 29U);
}
TEST(ManagerArchiveCatalog, RoundtripCreatedAdoptedLegacyAndExactAckPreservesOriginalWindow) {
    auto data = archive_data();
    for (unsigned mode = 0; mode != 3; ++mode) {
        if (mode == 1) { data.lineage->origin = mc::ArchiveOrigin::adopted; data.lineage->operation = aid(4); }
        if (mode == 2) { data.lineage.reset(); }
        for (const auto kind : {ipc::MessageKind::request, ipc::MessageKind::reply}) {
            const mc::Payload payload = kind == ipc::MessageKind::request ? mc::Payload{mc::ArchiveCatalogQuery{data}} : mc::Payload{mc::ArchiveCatalogReply{data}};
            const auto decoded = mc::decode(archive_encoded(payload, kind), kind);
            ASSERT_TRUE(decoded.value);
            if (kind == ipc::MessageKind::request) { EXPECT_EQ(std::get<mc::ArchiveCatalogQuery>(decoded.value->payload), std::get<mc::ArchiveCatalogQuery>(payload)); }
            else { EXPECT_EQ(std::get<mc::ArchiveCatalogReply>(decoded.value->payload), std::get<mc::ArchiveCatalogReply>(payload)); }
        }
    }
    const mc::ArchiveCatalogReply ack{mc::ArchiveCatalogAck{data.producer, data.sequence}};
    const auto decoded = mc::decode(archive_encoded(ack), ipc::MessageKind::reply); ASSERT_TRUE(decoded.value);
    EXPECT_EQ(std::get<mc::ArchiveCatalogReply>(decoded.value->payload), ack);
}
TEST(ManagerArchiveCatalog, GoldenPayloadPinsTagsAndLegacyAdoptionSemantics) {
    const auto hex = [](std::string_view bytes) {
        constexpr char digits[] = "0123456789abcdef"; std::string result;
        for (char value : bytes) { const auto byte = static_cast<unsigned char>(value); result.push_back(digits[byte >> 4]); result.push_back(digits[byte & 15]); } return result;
    };
    // Independent literal wire tags, lengths and values for the published v1
    // metadata contract. Do not derive these bytes from protobuf descriptors.
    const std::string base = "0a10" "00000000000000000000000000000001" "1001" "1832" "20a006"
        "2a20" "0900000000000000000000000000000000000000000000000000000000000000"
        "3210" "00000000000000000000000000000002" "38b424" "4001";
    const std::string lineage = "0801" "1210" "00000000000000000000000000000003";
    auto data = archive_data(); wire::Envelope raw;
    ASSERT_TRUE(raw.ParseFromString(archive_encoded(mc::ArchiveCatalogQuery{data}, ipc::MessageKind::request)));
    EXPECT_EQ(hex(raw.archive_catalog_query().SerializeAsString()), "0a6a" + base + "5216" + lineage + "1801");
    data.lineage->origin = mc::ArchiveOrigin::adopted; data.lineage->operation = aid(4);
    ASSERT_TRUE(raw.ParseFromString(archive_encoded(mc::ArchiveCatalogQuery{data}, ipc::MessageKind::request)));
    EXPECT_EQ(hex(raw.archive_catalog_query().SerializeAsString()), "0a7c" + base + "5228" + lineage + "1802" "2210" "00000000000000000000000000000004");
    data.lineage.reset();
    ASSERT_TRUE(raw.ParseFromString(archive_encoded(mc::ArchiveCatalogQuery{data}, ipc::MessageKind::request)));
    EXPECT_EQ(hex(raw.archive_catalog_query().SerializeAsString()), "0a54" + base + "4a00");
    ASSERT_TRUE(raw.ParseFromString(archive_encoded(mc::ArchiveCatalogReply{mc::ArchiveCatalogAck{data.producer, data.sequence}})));
    EXPECT_EQ(hex(raw.archive_catalog_reply().SerializeAsString()), "0a14" "0a10" "00000000000000000000000000000001" "1001");
}
TEST(ManagerArchiveCatalog, CorrelationSeparatesReadFromPublishAndDoesNotRefreshSampleTime) {
    const auto data = archive_data();
    mc::Message publish{archive_header(ipc::MessageKind::request), mc::ArchiveCatalogQuery{data}};
    mc::Message reply{archive_header(ipc::MessageKind::reply), mc::ArchiveCatalogReply{mc::ArchiveCatalogAck{data.producer, data.sequence}}};
    EXPECT_TRUE(mc::correlates(publish, reply));
    reply.payload = mc::ArchiveCatalogReply{mc::ArchiveCatalogAck{data.producer, 2}}; EXPECT_FALSE(mc::correlates(publish, reply));
    reply.payload = mc::ArchiveCatalogReply{data}; EXPECT_FALSE(mc::correlates(publish, reply));
    mc::Message read{publish.header, mc::ArchiveCatalogQuery{mc::GetArchiveCatalog{data.producer, data.lineage->branch}}};
    EXPECT_TRUE(mc::correlates(read, reply)); // Original worker sample predates this read request.
    auto changed = data; changed.valid_until_ns = reply.header.sampled_ns; reply.payload = mc::ArchiveCatalogReply{changed}; EXPECT_FALSE(mc::correlates(read, reply));
    changed = data; changed.producer = aid(99); reply.payload = mc::ArchiveCatalogReply{changed}; EXPECT_FALSE(mc::correlates(read, reply));
    changed = data; changed.lineage.reset(); reply.payload = mc::ArchiveCatalogReply{changed}; EXPECT_FALSE(mc::correlates(read, reply));
}
TEST(ManagerArchiveCatalog, MissingRequiredFieldsAndLineageStateFailClosed) {
    const auto original = archive_wire();
    for (int tag = 1; tag <= 8; ++tag) {
        auto raw = original; auto* data = raw.mutable_archive_catalog_reply()->mutable_sample();
        data->GetReflection()->ClearField(data, data->GetDescriptor()->FindFieldByNumber(tag));
        EXPECT_FALSE(mc::decode(raw.SerializeAsString(), ipc::MessageKind::reply).successful()) << tag;
    }
    for (int tag = 1; tag <= 3; ++tag) {
        auto raw = original; auto* lineage = raw.mutable_archive_catalog_reply()->mutable_sample()->mutable_lineage();
        lineage->GetReflection()->ClearField(lineage, lineage->GetDescriptor()->FindFieldByNumber(tag));
        EXPECT_FALSE(mc::decode(raw.SerializeAsString(), ipc::MessageKind::reply).successful()) << tag;
    }
    auto raw = original; raw.mutable_archive_catalog_reply()->mutable_sample()->clear_lineage_state();
    EXPECT_FALSE(mc::decode(raw.SerializeAsString(), ipc::MessageKind::reply).successful());
    raw = original; raw.mutable_archive_catalog_reply()->clear_result(); EXPECT_FALSE(mc::decode(raw.SerializeAsString(), ipc::MessageKind::reply).successful());
    wire::Envelope request; ASSERT_TRUE(request.ParseFromString(archive_encoded(mc::ArchiveCatalogQuery{mc::GetArchiveCatalog{}}, ipc::MessageKind::request)));
    request.mutable_archive_catalog_query()->clear_action(); EXPECT_FALSE(mc::decode(request.SerializeAsString(), ipc::MessageKind::request).successful());
}
TEST(ManagerArchiveCatalog, InvalidVersionsIdentityCountersAndExpiredOrOversizeWindowsAreRejected) {
    const auto rejects = [](const mc::ArchiveCatalogData& data) { EXPECT_TRUE(archive_encoded(mc::ArchiveCatalogReply{data}).empty()); };
    auto data = archive_data(); data.producer = {}; rejects(data);
    data = archive_data(); data.sequence = 0; rejects(data);
    data = archive_data(); data.sampled_ns = -1; rejects(data);
    data = archive_data(); data.sampled_ns = 201; rejects(data);
    data = archive_data(); data.valid_until_ns = 200; rejects(data);
    data = archive_data(); data.valid_until_ns = 500'000'051; rejects(data);
    data = archive_data(); data.hardware = {}; rejects(data);
    data = archive_data(); data.station = {}; rejects(data);
    data = archive_data(); data.common_address = 65535; rejects(data);
    data = archive_data(); data.data_schema = 2; rejects(data);
    data = archive_data(); data.lineage->format = 2; rejects(data);
    data = archive_data(); data.lineage->branch = {}; rejects(data);
    data = archive_data(); data.lineage->operation = aid(5); rejects(data);
    data = archive_data(); data.lineage->origin = mc::ArchiveOrigin::adopted; rejects(data);
    data.lineage->operation = ipc::Uuid{}; rejects(data);
    auto raw = archive_wire(); raw.mutable_archive_catalog_reply()->mutable_sample()->mutable_lineage()->set_origin(static_cast<wire::ArchiveOrigin>(99));
    EXPECT_FALSE(mc::decode(raw.SerializeAsString(), ipc::MessageKind::reply).successful());
    raw = archive_wire(); raw.mutable_archive_catalog_reply()->mutable_sample()->set_valid_until_mono_ns(std::numeric_limits<std::uint64_t>::max());
    EXPECT_FALSE(mc::decode(raw.SerializeAsString(), ipc::MessageKind::reply).successful());
    EXPECT_TRUE(archive_encoded(mc::ArchiveCatalogQuery{mc::GetArchiveCatalog{ipc::Uuid{}, {}}}, ipc::MessageKind::request).empty());
}
TEST(ManagerArchiveCatalog, NestedUnknownDuplicatesAndConflictingOneofCannotMerge) {
    auto raw = archive_wire(); auto* lineage = raw.mutable_archive_catalog_reply()->mutable_sample()->mutable_lineage();
    lineage->GetReflection()->MutableUnknownFields(lineage)->AddVarint(5, 1);
    EXPECT_FALSE(mc::decode(raw.SerializeAsString(), ipc::MessageKind::reply).successful());
    raw = archive_wire(); auto data = raw.archive_catalog_reply().sample().SerializeAsString(); data.append("\x10\x01", 2); // duplicate sequence
    std::string reply; archive_varint(reply, 18); archive_varint(reply, data.size()); reply.append(data);
    EXPECT_FALSE(mc::decode(raw_archive_body(raw, 61, reply), ipc::MessageKind::reply).successful());
    raw = archive_wire(); reply = raw.archive_catalog_reply().SerializeAsString(); reply.append("\x0a\x00", 2); // also ack
    EXPECT_FALSE(mc::decode(raw_archive_body(raw, 61, reply), ipc::MessageKind::reply).successful());
    raw = archive_wire(); raw.GetReflection()->MutableUnknownFields(&raw)->AddLengthDelimited(62, "");
    EXPECT_FALSE(mc::decode(raw.SerializeAsString(), ipc::MessageKind::reply).successful());
}
TEST(ManagerArchiveCatalog, PreParserCapsIdsHashAndWholeEnvelopeBeforeGeneratedAllocation) {
    auto raw = archive_wire(); raw.mutable_archive_catalog_reply()->mutable_sample()->set_producer_instance(std::string(17, 'x'));
    EXPECT_EQ(mc::decode(raw.SerializeAsString(), ipc::MessageKind::reply).error, ipc::CodecError::resource_limit);
    raw = archive_wire(); raw.mutable_archive_catalog_reply()->mutable_sample()->set_hardware_sha256(std::string(33, 'x'));
    EXPECT_EQ(mc::decode(raw.SerializeAsString(), ipc::MessageKind::reply).error, ipc::CodecError::resource_limit);
    raw = archive_wire(); raw.GetReflection()->MutableUnknownFields(&raw)->AddLengthDelimited(64, std::string(2048, 'x'));
    EXPECT_EQ(mc::decode(raw.SerializeAsString(), ipc::MessageKind::reply).error, ipc::CodecError::resource_limit);
    EXPECT_LT(archive_encoded(mc::ArchiveCatalogReply{archive_data()}).size(), mc::archive_catalog_message_cap);
}
class ArchiveHandler final : public mc::Handler {
public:
    std::atomic<unsigned> calls{};
    std::optional<mc::Payload> handle(const mc::RequestContext& ctx, const mc::Payload& payload) override {
        const auto* query = std::get_if<mc::ArchiveCatalogQuery>(&payload); if (!query) { return mc::Error{ipc::ErrorCode::unsupported_operation}; }
        ++calls;
        if (const auto* data = std::get_if<mc::ArchiveCatalogData>(&query->action)) { return mc::ArchiveCatalogReply{mc::ArchiveCatalogAck{data->producer, data->sequence}}; }
        auto data = archive_data(); data.sampled_ns = ctx.now_ns - 1; data.valid_until_ns = ctx.now_ns + 200'000'000;
        return mc::ArchiveCatalogReply{data};
    }
    void tick(std::int64_t) override {}
    void closed() noexcept override {}
};
struct ArchiveTransport {
    file_test::TempRoot directory, keys;
    struct Mask { mode_t old{::umask(0177)}; ~Mask() { ::umask(old); } } mask;
    std::shared_ptr<ArchiveHandler> handler = std::make_shared<ArchiveHandler>();
    ArchiveTransport() { for (const auto* name : {"server", "publisher", "reader", "time", "other", "legacy"}) { ipc::create_lab_keypair(keys.path, name); } }
    mc::ServerOptions settings() const {
        mc::ServerOptions result{directory.path, keys.path / "server.secret",
            {{keys.path / "publisher.public", "publisher", static_cast<unsigned>(mc::Role::archive_publisher)},
             {keys.path / "reader.public", "reader", static_cast<unsigned>(mc::Role::catalog_reader)},
             {keys.path / "time.public", "time", static_cast<unsigned>(mc::Role::time_reader)},
             {keys.path / "other.public", "other", static_cast<unsigned>(mc::Role::status_reader)},
             {keys.path / "legacy.public", "legacy", static_cast<unsigned>(mc::Role::archive_publisher)}}, handler, {}, "test"};
        result.enable_archive_catalog = true; result.resource_profile = ipc::ResourceProfile::low_memory_256_mib; return result;
    }
    mc::ClientOptions client(std::string_view name) const {
        mc::ClientOptions result{directory.path, keys.path / (std::string(name) + ".secret"), keys.path / (std::string(name) + ".public"), keys.path / "server.public", {}, {}};
        result.offer_archive_catalog = true; return result;
    }
    mc::ArchiveCatalogQuery publish() const {
        auto data = archive_data(); data.sampled_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
        data.valid_until_ns = data.sampled_ns + 400'000'000; return {data};
    }
};
void archive_error(const ipc::Result<mc::Message>& reply, ipc::ErrorCode expected) {
    ASSERT_TRUE(reply.value); const auto* error = std::get_if<mc::Error>(&reply.value->payload); ASSERT_TRUE(error); EXPECT_EQ(error->code, expected);
}
TEST(ManagerArchiveCatalog, AuthenticatedSocketRolesKeepPublisherReaderTimeAndStatusSeparate) {
    ArchiveTransport t; mc::Server server(t.settings()); server.start();
    mc::Client publisher(t.client("publisher")), reader(t.client("reader")), time(t.client("time")), other(t.client("other"));
    const auto call = [](mc::Client& client, mc::Payload payload) { return client.call(std::move(payload), std::chrono::steady_clock::now() + 2s); };
    const auto published = call(publisher, t.publish()); ASSERT_TRUE(published.value);
    const auto* published_reply = std::get_if<mc::ArchiveCatalogReply>(&published.value->payload); ASSERT_TRUE(published_reply);
    ASSERT_TRUE(std::holds_alternative<mc::ArchiveCatalogAck>(published_reply->result));
    const auto read = call(reader, mc::ArchiveCatalogQuery{mc::GetArchiveCatalog{}}); ASSERT_TRUE(read.value);
    const auto* read_reply = std::get_if<mc::ArchiveCatalogReply>(&read.value->payload); ASSERT_TRUE(read_reply);
    ASSERT_TRUE(std::holds_alternative<mc::ArchiveCatalogData>(read_reply->result));
    archive_error(call(publisher, mc::ArchiveCatalogQuery{mc::GetArchiveCatalog{}}), ipc::ErrorCode::forbidden);
    archive_error(call(reader, t.publish()), ipc::ErrorCode::forbidden);
    archive_error(call(time, t.publish()), ipc::ErrorCode::forbidden);
    archive_error(call(time, mc::ArchiveCatalogQuery{mc::GetArchiveCatalog{}}), ipc::ErrorCode::forbidden);
    archive_error(call(other, mc::ArchiveCatalogQuery{mc::GetArchiveCatalog{}}), ipc::ErrorCode::forbidden);
    archive_error(call(publisher, mc::GetTimeStatus{}), ipc::ErrorCode::forbidden);
    auto no_offer = t.client("legacy"); no_offer.offer_archive_catalog = false; mc::Client legacy(no_offer);
    archive_error(call(legacy, t.publish()), ipc::ErrorCode::unsupported_feature);
    auto required = t.client("other"); required.required_features = {std::string(mc::archive_catalog_v1)};
    mc::Client denied(required); archive_error(call(denied, mc::ArchiveCatalogQuery{mc::GetArchiveCatalog{}}), ipc::ErrorCode::unsupported_feature);
    EXPECT_EQ(t.handler->calls.load(), 2U);
}
TEST(ManagerArchiveCatalog, DisabledOrUnauthorizedServerCannotSelectRequiredFeature) {
    ArchiveTransport t; auto settings = t.settings(); settings.enable_archive_catalog = false; mc::Server server(settings); server.start();
    auto options = t.client("reader"); options.required_features = {std::string(mc::archive_catalog_v1)}; mc::Client reader(options);
    archive_error(reader.call(mc::ArchiveCatalogQuery{mc::GetArchiveCatalog{}}, std::chrono::steady_clock::now() + 2s), ipc::ErrorCode::unsupported_feature);
    EXPECT_EQ(t.handler->calls.load(), 0U);
}
}
