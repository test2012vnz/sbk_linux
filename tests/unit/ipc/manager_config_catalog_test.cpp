#include <sbk_edge/ipc/manager_config/client.hpp>
#include <sbk_edge/ipc/manager_config/codec.hpp>
#include <sbk_edge/ipc/manager_config/server.hpp>
#include <sbk_edge/ipc/query.hpp>
#include "manager_config/v1/manager_config.pb.h"
#include "support/durable_test_support.hpp"
#include "common.hpp"
#include <gtest/gtest.h>
#include <algorithm>
#include <atomic>
#include <limits>
#include <stdexcept>
#include <utility>
#include <sys/stat.h>

namespace {
using namespace sbk::edge;
namespace mc = ipc::manager_config;
namespace wire = mc::v1;
using namespace std::chrono_literals;
ipc::Uuid catalog_id(std::uint8_t n) { ipc::Uuid id{}; id.back() = n; return id; }
mc::ConfigCatalog sample(mc::CatalogOwner owner = mc::CatalogOwner::primary) {
    mc::ConfigCatalog value{owner, catalog_id(5), 2, 150, {catalog_id(6), "site", catalog_id(7), 1, catalog_id(8)},
        {9}, {10}, 1, 2, {{"network.json", "sbk.config.network", "1"}, {"site.json", "sbk.config.site", "1"}}};
    if (owner == mc::CatalogOwner::time_policy) {
        value.current.binding = "time-policy-v1"; value.generation_metadata_format = 2;
        value.documents = {{"time.json", "sbk.config.time", "1"}};
    }
    return value;
}
ipc::Header catalog_header(ipc::MessageKind kind) {
    ipc::Header h;
    h.kind = kind; h.request_id = catalog_id(1); h.client_instance = catalog_id(2); h.host_boot = catalog_id(3);
    h.clock = {ipc::ClockMode::time_namespace, 5, 6}; h.sampled_ns = kind == ipc::MessageKind::request ? 100 : 200; h.deadline_ns = 1000;
    if (kind == ipc::MessageKind::reply) { h.server_instance = catalog_id(4); }
    else { h.expected_server = catalog_id(4); }
    return h;
}
std::string catalog_encoded(const mc::Message& m) {
    const auto size = mc::encoded_size(m, m.header.kind);
    if (!size.value) { return {}; }
    std::string bytes(*size.value, '\0');
    return mc::encode_into(m, m.header.kind, bytes).successful() ? bytes : std::string{};
}
wire::Envelope wire_sample() {
    wire::Envelope result;
    const auto bytes = catalog_encoded({catalog_header(ipc::MessageKind::reply), sample()});
    if (!result.ParseFromString(bytes)) { throw std::runtime_error("catalog_fixture"); }
    return result;
}
void varint(std::string& out, std::uint64_t n) {
    while (n >= 128) { out.push_back(static_cast<char>((n & 127U) | 128U)); n >>= 7; }
    out.push_back(static_cast<char>(n));
}
std::string raw_body(wire::Envelope envelope, unsigned tag, std::string_view body) {
    envelope.clear_payload(); auto bytes = envelope.SerializeAsString();
    varint(bytes, (static_cast<std::uint64_t>(tag) << 3U) | 2U); varint(bytes, body.size()); bytes.append(body); return bytes;
}
mc::ConfigStorageInventory inventory_sample(std::int64_t began = 140, std::int64_t expires = 900) {
    return {{11}, 1, 2, began, expires, {{"sbk.config.binding", mc::ConfigStorageRange{1, 1}},
        {"sbk.config.generation", mc::ConfigStorageRange{1, 2}}, {"sbk.config.operations", mc::ConfigStorageRange{1, 1}},
        {"sbk.config.reset", {}}, {"sbk.config.reset-protocol", {}}, {"sbk.config.store", mc::ConfigStorageRange{2, 2}}}};
}
TEST(ManagerConfigCatalog, InventoryFeatureRequiresBothExplicitEnableAndBaseCapability) {
    mc::HelloRequest hello; hello.supported = {std::string(mc::storage_inventory_v1)}; hello.required = hello.supported;
    EXPECT_FALSE(mc::negotiate(hello, "test", {}, false, false, false, true));
    EXPECT_FALSE(mc::negotiate(hello, "test", {}, false, false, false, false, false, false, true));
    const auto selected = mc::negotiate(hello, "test", {}, false, false, false, true, false, false, true);
    ASSERT_TRUE(selected); EXPECT_EQ(selected->features, hello.required);
}
TEST(ManagerConfigCatalog, InventoryRoundtripKeepsRangesAbsenceAndExactRequestCorrelation) {
    auto value = sample(); value.inventory = inventory_sample();
    mc::Message query{catalog_header(ipc::MessageKind::request), mc::GetConfigCatalog{mc::CatalogOwner::primary, value.current, true}};
    mc::Message reply{catalog_header(ipc::MessageKind::reply), value};
    const auto bytes = catalog_encoded(reply); ASSERT_FALSE(bytes.empty());
    const auto decoded = mc::decode(bytes, ipc::MessageKind::reply); ASSERT_TRUE(decoded.value);
    EXPECT_EQ(std::get<mc::ConfigCatalog>(decoded.value->payload), value); EXPECT_LE(bytes.size(), mc::config_catalog_message_cap);
    EXPECT_TRUE(mc::correlates(query, reply)); EXPECT_EQ(mc::required_reply_feature(value), mc::storage_inventory_v1);
    std::get<mc::GetConfigCatalog>(query.payload).storage_inventory = false; EXPECT_FALSE(mc::correlates(query, reply));
    std::get<mc::GetConfigCatalog>(query.payload).storage_inventory = true;
    std::get<mc::ConfigCatalog>(reply.payload).inventory->began_ns = 99; EXPECT_FALSE(mc::correlates(query, reply));
}
TEST(ManagerConfigCatalog, InventoryBoundsAndAbsentRangeAmbiguityFailClosed) {
    const auto rejected = [](mc::ConfigStorageInventory inventory) {
        auto value = sample(); value.inventory = std::move(inventory);
        EXPECT_TRUE(catalog_encoded({catalog_header(ipc::MessageKind::reply), value}).empty());
    };
    auto value = inventory_sample(); value.binding_count = 0; rejected(value);
    value = inventory_sample(); value.generation_count = 9; rejected(value);
    value = inventory_sample(); value.valid_until_ns = 200; rejected(value);
    value = inventory_sample(); value.formats[0].observed->minimum = 0; rejected(value);
    value = inventory_sample(); value.formats[0].observed->maximum = 65536; rejected(value);
    value = inventory_sample(); std::swap(value.formats[0], value.formats[1]); rejected(value);
    auto sample_value = sample(); sample_value.inventory = inventory_sample(); wire::Envelope raw;
    ASSERT_TRUE(raw.ParseFromString(catalog_encoded({catalog_header(ipc::MessageKind::reply), sample_value})));
    raw.mutable_config_catalog()->mutable_inventory()->mutable_formats(3)->set_minimum(1);
    EXPECT_FALSE(mc::decode(raw.SerializeAsString(), ipc::MessageKind::reply).successful());
}
TEST(ManagerConfigCatalog, InventoryNestedFieldsAreStrictAndCannotExceedEnvelopeBudget) {
    auto value = sample(); value.inventory = inventory_sample(); wire::Envelope raw;
    ASSERT_TRUE(raw.ParseFromString(catalog_encoded({catalog_header(ipc::MessageKind::reply), value})));
    auto* inventory = raw.mutable_config_catalog()->mutable_inventory();
    inventory->GetReflection()->MutableUnknownFields(inventory)->AddVarint(99, 1);
    EXPECT_FALSE(mc::decode(raw.SerializeAsString(), ipc::MessageKind::reply).successful());
    raw.Clear(); ASSERT_TRUE(raw.ParseFromString(catalog_encoded({catalog_header(ipc::MessageKind::reply), value})));
    auto body = raw.config_catalog().SerializeAsString(); const auto repeated = raw.config_catalog().inventory().SerializeAsString();
    varint(body, (11U << 3U) | 2U); varint(body, repeated.size()); body += repeated;
    EXPECT_FALSE(mc::decode(raw_body(raw, 59, body), ipc::MessageKind::reply).successful());
    value.documents.clear(); value.inventory->formats.clear();
    for (unsigned i = 0; i < 8; ++i) { value.documents.push_back({std::string(57, 'a') + std::to_string(i) + ".json", std::string(128, 'a'), std::string(128, '1')}); }
    for (unsigned i = 0; i < 16; ++i) { value.inventory->formats.push_back({std::string(63, 'a') + static_cast<char>('a' + i), mc::ConfigStorageRange{1, 1}}); }
    EXPECT_EQ(mc::encoded_size({catalog_header(ipc::MessageKind::reply), value}, ipc::MessageKind::reply).error, ipc::CodecError::resource_limit);
}
TEST(ManagerConfigCatalog, FeatureIsExplicitAndAdditive) {
    mc::HelloRequest hello; hello.supported = {std::string(mc::config_catalog_read_v1)}; hello.required = hello.supported;
    EXPECT_FALSE(mc::negotiate(hello, "test"));
    auto agreed = mc::negotiate(hello, "test", {}, false, false, false, true);
    ASSERT_TRUE(agreed); EXPECT_EQ(agreed->features, hello.supported);
    EXPECT_EQ(agreed->limits, hello.limits);
    hello.supported.clear(); hello.required.clear();
    agreed = mc::negotiate(hello, "test", {}, false, false, false, true);
    ASSERT_TRUE(agreed); EXPECT_TRUE(agreed->features.empty());
    EXPECT_EQ(mc::required_reply_feature(sample()), mc::config_catalog_read_v1);
}
TEST(ManagerConfigCatalog, TimePolicyFeatureRequiresExplicitSupportAndBaseServiceCapability) {
    mc::HelloRequest hello; hello.supported = {std::string(mc::time_policy_catalog_v1)}; hello.required = hello.supported;
    EXPECT_FALSE(mc::negotiate(hello, "test", {}, false, false, false, true));
    EXPECT_FALSE(mc::negotiate(hello, "test", {}, false, false, false, false, false, true));
    const auto agreed = mc::negotiate(hello, "test", {}, false, false, false, true, false, true);
    ASSERT_TRUE(agreed); EXPECT_EQ(agreed->features, hello.supported); EXPECT_EQ(agreed->limits, hello.limits);
    hello.supported.clear(); hello.required.clear();
    const auto absent = mc::negotiate(hello, "test", {}, false, false, false, true, false, true);
    ASSERT_TRUE(absent); EXPECT_TRUE(absent->features.empty());
}
TEST(ManagerConfigCatalog, TimePolicyRoundtripRequiresItsOwnFeatureAndExactVersionBinding) {
    const auto value = sample(mc::CatalogOwner::time_policy);
    mc::Message request{catalog_header(ipc::MessageKind::request), mc::GetConfigCatalog{mc::CatalogOwner::time_policy, value.current}};
    mc::Message reply{catalog_header(ipc::MessageKind::reply), value};
    const auto decoded = mc::decode(catalog_encoded(reply), ipc::MessageKind::reply);
    ASSERT_TRUE(decoded.value); EXPECT_EQ(std::get<mc::ConfigCatalog>(decoded.value->payload), value);
    EXPECT_TRUE(mc::decode(catalog_encoded(request), ipc::MessageKind::request).successful());
    EXPECT_EQ(mc::required_reply_feature(value), mc::time_policy_catalog_v1); EXPECT_TRUE(mc::correlates(request, reply));
    auto& body = std::get<mc::ConfigCatalog>(reply.payload);
    ++body.current.revision; EXPECT_FALSE(mc::correlates(request, reply)); body = value;
    body.owner = mc::CatalogOwner::primary; EXPECT_FALSE(mc::correlates(request, reply));
}
TEST(ManagerConfigCatalog, TimePolicyInventoryAndAuditedFormatsAreClosedWithoutChangingLegacy) {
    const auto rejects = [](mc::ConfigCatalog value) { EXPECT_TRUE(catalog_encoded({catalog_header(ipc::MessageKind::reply), std::move(value)}).empty()); };
    auto value = sample(mc::CatalogOwner::time_policy); value.current.binding = "site"; rejects(value);
    value = sample(mc::CatalogOwner::time_policy); value.generation_metadata_format = 1; rejects(value);
    value = sample(mc::CatalogOwner::time_policy); value.documents.push_back({"vpn.json", "sbk.config.vpn", "1"}); rejects(value);
    value = sample(mc::CatalogOwner::time_policy); value.documents[0].name = "site.json"; rejects(value);
    value = sample(mc::CatalogOwner::time_policy); value.documents[0].schema_id = "sbk.config.site"; rejects(value);
    value = sample(mc::CatalogOwner::time_policy); value.documents[0].schema_version = "2"; rejects(value);
    value = sample(mc::CatalogOwner::time_policy); value.store_metadata_format = 3;
    EXPECT_FALSE(catalog_encoded({catalog_header(ipc::MessageKind::reply), value}).empty());
    auto expected = value.current; expected.binding = "site";
    EXPECT_TRUE(catalog_encoded({catalog_header(ipc::MessageKind::request), mc::GetConfigCatalog{mc::CatalogOwner::time_policy, expected}}).empty());
    EXPECT_FALSE(catalog_encoded({catalog_header(ipc::MessageKind::reply), sample()}).empty());
}
TEST(ManagerConfigCatalog, TimePolicyRejectsWrongMetadataOnDecodeAndUnknownOwnerFour) {
    wire::Envelope original;
    ASSERT_TRUE(original.ParseFromString(catalog_encoded({catalog_header(ipc::MessageKind::reply), sample(mc::CatalogOwner::time_policy)})));
    auto raw = original; raw.mutable_config_catalog()->mutable_current()->set_binding("site");
    EXPECT_FALSE(mc::decode(raw.SerializeAsString(), ipc::MessageKind::reply).successful());
    raw = original; raw.mutable_config_catalog()->mutable_documents(0)->set_schema_version("2");
    EXPECT_FALSE(mc::decode(raw.SerializeAsString(), ipc::MessageKind::reply).successful());
    raw = original; raw.mutable_config_catalog()->set_generation_metadata_format(1);
    EXPECT_FALSE(mc::decode(raw.SerializeAsString(), ipc::MessageKind::reply).successful());
    raw = original; raw.mutable_config_catalog()->set_owner(static_cast<wire::CatalogOwner>(4));
    EXPECT_FALSE(mc::decode(raw.SerializeAsString(), ipc::MessageKind::reply).successful());
    wire::Envelope query;
    const auto version = sample(mc::CatalogOwner::time_policy).current;
    ASSERT_TRUE(query.ParseFromString(catalog_encoded({catalog_header(ipc::MessageKind::request), mc::GetConfigCatalog{mc::CatalogOwner::time_policy, version}})));
    query.mutable_get_config_catalog()->mutable_expected()->set_binding("site");
    EXPECT_FALSE(mc::decode(query.SerializeAsString(), ipc::MessageKind::request).successful());
}
TEST(ManagerConfigCatalog, LiteralQueryTagsAndExistingOwnerNumbersStayStable) {
    for (const auto owner : {mc::CatalogOwner::primary, mc::CatalogOwner::polling, mc::CatalogOwner::time_policy}) {
        const auto bytes = catalog_encoded({catalog_header(ipc::MessageKind::request), mc::GetConfigCatalog{owner, {}}});
        wire::Envelope raw; ASSERT_TRUE(raw.ParseFromString(bytes));
        const char number = owner == mc::CatalogOwner::primary ? '\x01' : owner == mc::CatalogOwner::polling ? '\x02' : '\x03';
        const std::string literal = std::string("\x08", 1) + number;
        EXPECT_EQ(raw.get_config_catalog().SerializeAsString(), literal);
        raw.clear_payload();
        EXPECT_EQ(bytes, raw.SerializeAsString() + std::string("\xd2\x03\x02", 3) + literal);
    }
    EXPECT_EQ(wire::Envelope::descriptor()->FindFieldByName("config_catalog")->number(), 59);
}
TEST(ManagerConfigCatalog, RoundtripKeepsOriginalProgressAndExactCorrelation) {
    const auto s = sample();
    mc::Message request{catalog_header(ipc::MessageKind::request), mc::GetConfigCatalog{mc::CatalogOwner::primary, s.current}};
    mc::Message reply{catalog_header(ipc::MessageKind::reply), s};
    const auto decoded = mc::decode(catalog_encoded(reply), ipc::MessageKind::reply);
    ASSERT_TRUE(decoded.value); EXPECT_EQ(std::get<mc::ConfigCatalog>(decoded.value->payload), s);
    ASSERT_TRUE(mc::decode(catalog_encoded(request), ipc::MessageKind::request).value);
    EXPECT_TRUE(mc::correlates(request, reply));
    auto& body = std::get<mc::ConfigCatalog>(reply.payload);
    body.owner = mc::CatalogOwner::polling; EXPECT_FALSE(mc::correlates(request, reply)); body = s;
    ++body.current.revision; EXPECT_FALSE(mc::correlates(request, reply)); body = s;
    body.sampled_ns = 99; EXPECT_FALSE(mc::correlates(request, reply));
    body.sampled_ns = 201; EXPECT_FALSE(mc::correlates(request, reply));
    EXPECT_TRUE(catalog_encoded(reply).empty());
    reply.payload = s; reply.header.host_boot = catalog_id(99); EXPECT_FALSE(mc::correlates(request, reply));
}
TEST(ManagerConfigCatalog, RejectsInvalidMetadataAndOrderingBeforeEncode) {
    const auto rejects = [](mc::ConfigCatalog s) { EXPECT_TRUE(catalog_encoded({catalog_header(ipc::MessageKind::reply), std::move(s)}).empty()); };
    auto s = sample(); s.producer = {}; rejects(s);
    s = sample(); s.sequence = 0; rejects(s);
    s = sample(); s.sampled_ns = -1; rejects(s);
    s = sample(); s.hardware = {}; rejects(s);
    s = sample(); s.content = {}; rejects(s);
    s = sample(); s.generation_metadata_format = 2; s.store_metadata_format = 1; rejects(s);
    s = sample(); s.store_metadata_format = 4; rejects(s);
    s = sample(); s.documents.clear(); rejects(s);
    s = sample(); std::swap(s.documents[0], s.documents[1]); rejects(s);
    s = sample(); s.documents[1] = s.documents[0]; rejects(s);
    s = sample(); s.documents[0].name = "../site.json"; rejects(s);
    s = sample(); s.documents[0].schema_id.assign(129, 'x'); rejects(s);
    s = sample(); s.documents[0].schema_version = std::string("1\0x", 3); rejects(s);
    EXPECT_TRUE(catalog_encoded({catalog_header(ipc::MessageKind::request), mc::GetConfigCatalog{}}).empty());
}
TEST(ManagerConfigCatalog, AllRequiredPresenceAndClosedEnumsAreChecked) {
    auto original = wire_sample();
    for (int tag = 1; tag <= 9; ++tag) {
        auto raw = original; auto* body = raw.mutable_config_catalog();
        body->GetReflection()->ClearField(body, body->GetDescriptor()->FindFieldByNumber(tag));
        EXPECT_FALSE(mc::decode(raw.SerializeAsString(), ipc::MessageKind::reply).successful()) << tag;
    }
    for (int tag = 1; tag <= 3; ++tag) {
        auto raw = original; auto* row = raw.mutable_config_catalog()->mutable_documents(0);
        row->GetReflection()->ClearField(row, row->GetDescriptor()->FindFieldByNumber(tag));
        EXPECT_FALSE(mc::decode(raw.SerializeAsString(), ipc::MessageKind::reply).successful()) << tag;
    }
    auto raw = original; raw.mutable_config_catalog()->set_owner(static_cast<wire::CatalogOwner>(999));
    EXPECT_FALSE(mc::decode(raw.SerializeAsString(), ipc::MessageKind::reply).successful());
    raw = original; raw.mutable_config_catalog()->set_sampled_mono_ns(std::numeric_limits<std::uint64_t>::max());
    EXPECT_FALSE(mc::decode(raw.SerializeAsString(), ipc::MessageKind::reply).successful());
    wire::Envelope request;
    ASSERT_TRUE(request.ParseFromString(catalog_encoded({catalog_header(ipc::MessageKind::request), mc::GetConfigCatalog{mc::CatalogOwner::polling, {}}})));
    request.mutable_get_config_catalog()->clear_owner();
    EXPECT_FALSE(mc::decode(request.SerializeAsString(), ipc::MessageKind::request).successful());
}
TEST(ManagerConfigCatalog, PostResetStoreFormatThreeRoundtripsWithoutChangingGeneration) {
    auto s = sample(); s.generation_metadata_format = 2; s.store_metadata_format = 3;
    const auto decoded = mc::decode(catalog_encoded({catalog_header(ipc::MessageKind::reply), s}), ipc::MessageKind::reply);
    ASSERT_TRUE(decoded.value); EXPECT_EQ(std::get<mc::ConfigCatalog>(decoded.value->payload), s);
}
TEST(ManagerConfigCatalog, NestedUnknownAndDuplicateFieldsFailClosed) {
    auto raw = wire_sample(); auto* body = raw.mutable_config_catalog();
    body->GetReflection()->MutableUnknownFields(body)->AddVarint(12, 1);
    EXPECT_FALSE(mc::decode(raw.SerializeAsString(), ipc::MessageKind::reply).successful());
    raw = wire_sample(); auto* row = raw.mutable_config_catalog()->mutable_documents(0);
    row->GetReflection()->MutableUnknownFields(row)->AddVarint(4, 1);
    EXPECT_FALSE(mc::decode(raw.SerializeAsString(), ipc::MessageKind::reply).successful());
    raw = wire_sample(); auto* version = raw.mutable_config_catalog()->mutable_current();
    version->GetReflection()->MutableUnknownFields(version)->AddVarint(6, 1);
    EXPECT_FALSE(mc::decode(raw.SerializeAsString(), ipc::MessageKind::reply).successful());
    raw = wire_sample(); auto duplicate = raw.config_catalog().SerializeAsString(); duplicate += std::string("\x08\x01", 2);
    EXPECT_FALSE(mc::decode(raw_body(raw, 59, duplicate), ipc::MessageKind::reply).successful());
    wire::Envelope request;
    ASSERT_TRUE(request.ParseFromString(catalog_encoded({catalog_header(ipc::MessageKind::request), mc::GetConfigCatalog{mc::CatalogOwner::primary, {}}})));
    auto* query = request.mutable_get_config_catalog(); query->GetReflection()->MutableUnknownFields(query)->AddVarint(4, 1);
    EXPECT_FALSE(mc::decode(request.SerializeAsString(), ipc::MessageKind::request).successful());
}
TEST(ManagerConfigCatalog, PreParserBudgetsCoverDocumentsStringsAndWholeEnvelope) {
    auto raw = wire_sample();
    while (raw.config_catalog().documents_size() < 9) { *raw.mutable_config_catalog()->add_documents() = raw.config_catalog().documents(0); }
    EXPECT_EQ(mc::decode(raw.SerializeAsString(), ipc::MessageKind::reply).error, ipc::CodecError::resource_limit);
    raw = wire_sample(); raw.mutable_config_catalog()->mutable_documents(0)->set_schema_version(std::string(129, 'x'));
    EXPECT_EQ(mc::decode(raw.SerializeAsString(), ipc::MessageKind::reply).error, ipc::CodecError::resource_limit);
    raw = wire_sample(); raw.GetReflection()->MutableUnknownFields(&raw)->AddLengthDelimited(64, std::string(4096, 'x'));
    EXPECT_EQ(mc::decode(raw.SerializeAsString(), ipc::MessageKind::reply).error, ipc::CodecError::resource_limit);
    auto s = sample(); s.documents.clear();
    for (char c = 'a'; c <= 'h'; ++c) { s.documents.push_back({std::string(59, c) + ".json", std::string(128, 'x'), std::string(128, 'y')}); }
    const auto bytes = catalog_encoded({catalog_header(ipc::MessageKind::reply), s});
    ASSERT_FALSE(bytes.empty()); EXPECT_LT(bytes.size(), mc::config_catalog_message_cap);
    EXPECT_TRUE(mc::decode(bytes, ipc::MessageKind::reply).successful());
}
class CatalogHandler final : public mc::Handler {
public:
    void tick(std::int64_t) override {}
    void closed() noexcept override {}
    std::optional<mc::Payload> handle(const mc::RequestContext& context, const mc::Payload& payload) override {
        const auto* query = std::get_if<mc::GetConfigCatalog>(&payload);
        if (!query) { return mc::Error{ipc::ErrorCode::bad_request}; }
        ++reads; auto s = sample(force_time.load() ? mc::CatalogOwner::time_policy : query->owner); s.sampled_ns = context.now_ns;
        if (query->storage_inventory) { s.inventory = inventory_sample(context.now_ns, std::min(context.deadline_ns, context.now_ns + 300'000'000)); }
        return s;
    }
    std::atomic<unsigned> reads{};
    std::atomic_bool force_time{};
};
struct CatalogTransport {
    file_test::TempRoot directory, keys;
    // Private directories need execute permission; restrict file/socket creation
    // only after TempRoot has created its 0700 directories.
    struct Mask { mode_t old{::umask(0177)}; ~Mask() { ::umask(old); } } mask;
    std::shared_ptr<CatalogHandler> handler = std::make_shared<CatalogHandler>();
    CatalogTransport() { for (auto* name : {"server", "catalog", "other"}) { ipc::create_lab_keypair(keys.path, name); } }
    mc::ServerOptions settings() const {
        return {directory.path, keys.path / "server.secret",
            {{keys.path / "catalog.public", "catalog", static_cast<unsigned>(mc::Role::catalog_reader)},
             {keys.path / "other.public", "other", static_cast<unsigned>(mc::Role::status_reader)}}, handler, {}, "test"};
    }
    mc::ClientOptions client(std::string_view who) const {
        mc::ClientOptions options{directory.path, keys.path / (std::string(who) + ".secret"), keys.path / (std::string(who) + ".public"), keys.path / "server.public", {}, {}};
        options.offer_config_catalog = true; return options;
    }
};
void expect_error(const ipc::Result<mc::Message>& reply, ipc::ErrorCode code) {
    ASSERT_TRUE(reply.value); const auto* error = std::get_if<mc::Error>(&reply.value->payload); ASSERT_TRUE(error); EXPECT_EQ(error->code, code);
}
TEST(ManagerConfigCatalog, TransportRoleAndNegotiationDoNotBroadenOtherAccess) {
    CatalogTransport t; auto settings = t.settings(); settings.enable_config_catalog = true;
    mc::Server server(settings); server.start();
    mc::Client client(t.client("catalog"));
    auto reply = client.call(mc::GetConfigCatalog{mc::CatalogOwner::primary, {}}, std::chrono::steady_clock::now() + 2s);
    ASSERT_TRUE(reply.value); ASSERT_TRUE(std::holds_alternative<mc::ConfigCatalog>(reply.value->payload));
    expect_error(client.call(mc::GetOwnerStatus{}, std::chrono::steady_clock::now() + 2s), ipc::ErrorCode::forbidden);
    expect_error(client.call(mc::GetTimeStatus{}, std::chrono::steady_clock::now() + 2s), ipc::ErrorCode::forbidden);
    mc::Client other(t.client("other"));
    expect_error(other.call(mc::GetConfigCatalog{mc::CatalogOwner::primary, {}}, std::chrono::steady_clock::now() + 2s), ipc::ErrorCode::forbidden);
    auto no_offer = t.client("catalog"); no_offer.offer_config_catalog = false;
    mc::Client legacy(no_offer);
    expect_error(legacy.call(mc::GetConfigCatalog{mc::CatalogOwner::polling, {}}, std::chrono::steady_clock::now() + 2s), ipc::ErrorCode::unsupported_feature);
    auto required = t.client("other"); required.required_features = {std::string(mc::config_catalog_read_v1)};
    mc::Client denied(required);
    expect_error(denied.call(mc::GetConfigCatalog{mc::CatalogOwner::primary, {}}, std::chrono::steady_clock::now() + 2s), ipc::ErrorCode::unsupported_feature);
    EXPECT_EQ(t.handler->reads.load(), 1U);
}
TEST(ManagerConfigCatalog, DisabledServerCannotSelectRequiredCatalogFeature) {
    CatalogTransport t; mc::Server server(t.settings()); server.start();
    auto options = t.client("catalog"); options.required_features = {std::string(mc::config_catalog_read_v1)};
    mc::Client client(options);
    expect_error(client.call(mc::GetConfigCatalog{mc::CatalogOwner::primary, {}}, std::chrono::steady_clock::now() + 2s), ipc::ErrorCode::unsupported_feature);
    EXPECT_EQ(t.handler->reads.load(), 0U);
}
TEST(ManagerConfigCatalog, TimePolicyTransportRequiresNegotiationAndKeepsRolesSeparate) {
    CatalogTransport t; auto settings = t.settings(); settings.enable_config_catalog = true; settings.enable_time_policy_catalog = true;
    settings.enable_time = true; settings.peers[1].roles = static_cast<unsigned>(mc::Role::time_reader);
    mc::Server server(settings); server.start();
    auto options = t.client("catalog"); options.offer_time_policy_catalog = true;
    options.required_features = {std::string(mc::config_catalog_read_v1), std::string(mc::time_policy_catalog_v1)};
    mc::Client client(options);
    const auto reply = client.call(mc::GetConfigCatalog{mc::CatalogOwner::time_policy, {}}, std::chrono::steady_clock::now() + 2s);
    ASSERT_TRUE(reply.value); ASSERT_TRUE(std::holds_alternative<mc::ConfigCatalog>(reply.value->payload));
    EXPECT_EQ(std::get<mc::ConfigCatalog>(reply.value->payload).owner, mc::CatalogOwner::time_policy);
    expect_error(client.call(mc::GetTimeStatus{}, std::chrono::steady_clock::now() + 2s), ipc::ErrorCode::forbidden);
    auto time_reader = t.client("other"); time_reader.offer_time = true; time_reader.offer_time_policy_catalog = true;
    mc::Client other(time_reader);
    const auto denied = other.call(mc::GetConfigCatalog{mc::CatalogOwner::time_policy, {}}, std::chrono::steady_clock::now() + 2s);
    EXPECT_FALSE(denied.value); EXPECT_EQ(denied.error, ipc::CodecError::unsupported_feature);
    EXPECT_EQ(t.handler->reads.load(), 1U);
}
TEST(ManagerConfigCatalog, TimePolicyWithoutOfferIsRejectedBeforeSendingAnyCatalogRequest) {
    CatalogTransport t; auto settings = t.settings(); settings.enable_config_catalog = true; settings.enable_time_policy_catalog = true;
    mc::Server server(settings); server.start(); mc::Client client(t.client("catalog"));
    const auto denied = client.call(mc::GetConfigCatalog{mc::CatalogOwner::time_policy, {}}, std::chrono::steady_clock::now() + 2s);
    EXPECT_FALSE(denied.value); EXPECT_EQ(denied.error, ipc::CodecError::unsupported_feature);
    EXPECT_EQ(t.handler->reads.load(), 0U);
    const auto legacy = client.call(mc::GetConfigCatalog{mc::CatalogOwner::primary, {}}, std::chrono::steady_clock::now() + 2s);
    ASSERT_TRUE(legacy.value); EXPECT_TRUE(std::holds_alternative<mc::ConfigCatalog>(legacy.value->payload));
}
TEST(ManagerConfigCatalog, TimePolicyDisabledOrMissingBaseCapabilityCannotBeRequired) {
    CatalogTransport t;
    for (bool base : {false, true}) {
        auto settings = t.settings(); settings.enable_config_catalog = base; settings.enable_time_policy_catalog = !base;
        mc::Server server(settings); server.start();
        auto options = t.client("catalog"); options.offer_time_policy_catalog = true;
        options.required_features = {std::string(mc::time_policy_catalog_v1)};
        mc::Client client(options);
        expect_error(client.call(mc::GetConfigCatalog{mc::CatalogOwner::time_policy, {}}, std::chrono::steady_clock::now() + 2s), ipc::ErrorCode::unsupported_feature);
    }
    EXPECT_EQ(t.handler->reads.load(), 0U);
}
TEST(ManagerConfigCatalog, ReplyGateCannotLeakTimePolicyToLegacyCatalogClient) {
    CatalogTransport t; t.handler->force_time.store(true);
    auto settings = t.settings(); settings.enable_config_catalog = true; settings.enable_time_policy_catalog = true;
    mc::Server server(settings); server.start(); mc::Client client(t.client("catalog"));
    expect_error(client.call(mc::GetConfigCatalog{mc::CatalogOwner::primary, {}}, std::chrono::steady_clock::now() + 2s), ipc::ErrorCode::unsupported_feature);
    EXPECT_EQ(t.handler->reads.load(), 1U);
}
class DirectCatalogPeer final {
public:
    DirectCatalogPeer(const CatalogTransport& fixture, std::string name)
        : socket_(*context_, zmq::socket_type::dealer) {
        ipc::transport::configure(socket_, mc::reply_cap); socket_.set(zmq::sockopt::immediate, 1);
        ipc::transport::client_keys(socket_, {fixture.directory.path, fixture.keys.path / (name + ".secret"),
            fixture.keys.path / (name + ".public"), fixture.keys.path / "server.public", {}, false});
        socket_.connect(platform::linux::query_endpoint_uri(fixture.directory.path));
    }
    mc::Message exchange(mc::Payload payload) {
        const auto now = clock_.check(); if (!now) { throw std::runtime_error("catalog_direct_clock"); }
        ipc::Header header; header.kind = ipc::MessageKind::request; header.request_id = ipc::transport::uuid();
        header.client_instance = client_; header.host_boot = clock_.boot(); header.clock = clock_.identity();
        header.sampled_ns = *now;
        header.deadline_ns = *now + std::chrono::duration_cast<std::chrono::nanoseconds>(1s).count(); header.expected_server = server_;
        mc::Message request{header, std::move(payload)}; const auto bytes = catalog_encoded(request);
        if (bytes.empty()) { throw std::runtime_error("catalog_direct_frame"); }
        const auto deadline = std::chrono::steady_clock::now() + 1s; bool sent{};
        while (std::chrono::steady_clock::now() < deadline) {
            if (!sent) { sent = socket_.send(zmq::buffer(bytes), zmq::send_flags::dontwait).has_value(); }
            if (!ipc::transport::readable(socket_, 5)) { continue; }
            zmq::message_t frame;
            if (!socket_.recv(frame, zmq::recv_flags::dontwait) || frame.more()) { throw std::runtime_error("catalog_direct_reply"); }
            auto result = mc::decode({static_cast<const char*>(frame.data()), frame.size()}, ipc::MessageKind::reply);
            if (!result.value || !mc::correlates(request, *result.value)) { throw std::runtime_error("catalog_direct_correlation"); }
            server_ = result.value->header.server_instance; return std::move(*result.value);
        }
        throw std::runtime_error("catalog_direct_timeout");
    }
private:
    std::shared_ptr<zmq::context_t> context_ = ipc::transport::shared_context();
    zmq::socket_t socket_;
    ipc::transport::Clock clock_{{}};
    ipc::Uuid client_ = ipc::transport::uuid();
    std::optional<ipc::Uuid> server_;
};
TEST(ManagerConfigCatalog, InventoryTransportUsesOptInAndKeepsOneCatalogRole) {
    CatalogTransport fixture; auto options = fixture.settings(); options.enable_config_catalog = true; options.enable_storage_inventory = true;
    mc::Server server(options); server.start();
    auto settings = fixture.client("catalog"); mc::Client legacy(settings);
    const auto denied = legacy.call(mc::GetConfigCatalog{mc::CatalogOwner::primary, {}, true}, std::chrono::steady_clock::now() + 2s);
    EXPECT_EQ(denied.error, ipc::CodecError::unsupported_feature); EXPECT_EQ(fixture.handler->reads.load(), 0U);
    settings.offer_storage_inventory = true; settings.required_features = {std::string(mc::storage_inventory_v1)};
    mc::Client actual(settings); const auto result = actual.call(mc::GetConfigCatalog{mc::CatalogOwner::primary, {}, true}, std::chrono::steady_clock::now() + 2s);
    ASSERT_TRUE(result.value); ASSERT_TRUE(std::holds_alternative<mc::ConfigCatalog>(result.value->payload));
    EXPECT_TRUE(std::get<mc::ConfigCatalog>(result.value->payload).inventory);
    expect_error(actual.call(mc::GetOwnerStatus{}, std::chrono::steady_clock::now() + 2s), ipc::ErrorCode::forbidden);
    DirectCatalogPeer other(fixture, "other"); mc::HelloRequest hello; hello.supported = {std::string(mc::storage_inventory_v1)};
    ASSERT_TRUE(std::holds_alternative<mc::HelloReply>(other.exchange(hello).payload));
    const auto forbidden = other.exchange(mc::GetConfigCatalog{mc::CatalogOwner::primary, {}, true});
    ASSERT_TRUE(std::holds_alternative<mc::Error>(forbidden.payload)); EXPECT_EQ(std::get<mc::Error>(forbidden.payload).code, ipc::ErrorCode::forbidden);
}
TEST(ManagerConfigCatalog, RawPeerCannotBypassInventoryFeatureNegotiation) {
    CatalogTransport fixture; auto settings = fixture.settings(); settings.enable_config_catalog = true; settings.enable_storage_inventory = true;
    mc::Server server(settings); server.start(); DirectCatalogPeer peer(fixture, "catalog");
    mc::HelloRequest hello; hello.supported = {std::string(mc::config_catalog_read_v1)};
    ASSERT_TRUE(std::holds_alternative<mc::HelloReply>(peer.exchange(hello).payload));
    const auto denied = peer.exchange(mc::GetConfigCatalog{mc::CatalogOwner::primary, {}, true});
    ASSERT_TRUE(std::holds_alternative<mc::Error>(denied.payload)); EXPECT_EQ(std::get<mc::Error>(denied.payload).code, ipc::ErrorCode::unsupported_feature);
    EXPECT_EQ(fixture.handler->reads.load(), 0U);
}
TEST(ManagerConfigCatalog, DisabledInventoryServerRejectsRequiredCapabilityBeforeHandler) {
    CatalogTransport fixture; auto settings = fixture.settings(); settings.enable_config_catalog = true;
    mc::Server server(settings); server.start(); auto options = fixture.client("catalog");
    options.offer_storage_inventory = true; options.required_features = {std::string(mc::storage_inventory_v1)};
    mc::Client client(options);
    expect_error(client.call(mc::GetConfigCatalog{mc::CatalogOwner::primary, {}, true}, std::chrono::steady_clock::now() + 2s), ipc::ErrorCode::unsupported_feature);
    EXPECT_EQ(fixture.handler->reads.load(), 0U);
}
TEST(ManagerConfigCatalog, ServerGatesTimePolicyWithoutRelyingOnClientPreflight) {
    CatalogTransport fixture;
    for (bool reader : {false, true}) {
        auto settings = fixture.settings(); settings.enable_config_catalog = true; settings.enable_time_policy_catalog = true;
        settings.peers[1].roles = static_cast<unsigned>(mc::Role::time_reader);
        mc::Server server(settings); server.start();
        DirectCatalogPeer peer(fixture, reader ? "catalog" : "other");
        mc::HelloRequest hello; hello.supported = {std::string(mc::config_catalog_read_v1)};
        const auto negotiated = peer.exchange(hello);
        ASSERT_TRUE(std::holds_alternative<mc::HelloReply>(negotiated.payload));
        const auto denied = peer.exchange(mc::GetConfigCatalog{mc::CatalogOwner::time_policy, {}});
        ASSERT_TRUE(std::holds_alternative<mc::Error>(denied.payload));
        EXPECT_EQ(std::get<mc::Error>(denied.payload).code, reader ? ipc::ErrorCode::unsupported_feature : ipc::ErrorCode::forbidden);
    }
    EXPECT_EQ(fixture.handler->reads.load(), 0U);
}
TEST(ManagerConfigCatalog, RawInventoryTimeReadRequiresBothNegotiatedCapabilities) {
    CatalogTransport fixture; auto settings = fixture.settings();
    settings.enable_config_catalog = true; settings.enable_storage_inventory = true; settings.enable_time_policy_catalog = true;
    mc::Server server(settings); server.start(); DirectCatalogPeer peer(fixture, "catalog");
    mc::HelloRequest hello; hello.supported = {std::string(mc::storage_inventory_v1)};
    ASSERT_TRUE(std::holds_alternative<mc::HelloReply>(peer.exchange(hello).payload));
    const auto denied = peer.exchange(mc::GetConfigCatalog{mc::CatalogOwner::time_policy, {}, true});
    ASSERT_TRUE(std::holds_alternative<mc::Error>(denied.payload));
    EXPECT_EQ(std::get<mc::Error>(denied.payload).code, ipc::ErrorCode::unsupported_feature);
    EXPECT_EQ(fixture.handler->reads.load(), 0U);
    hello.supported.push_back(std::string(mc::time_policy_catalog_v1));
    DirectCatalogPeer complete(fixture, "catalog");
    ASSERT_TRUE(std::holds_alternative<mc::HelloReply>(complete.exchange(hello).payload));
    const auto captured = complete.exchange(mc::GetConfigCatalog{mc::CatalogOwner::time_policy, {}, true});
    ASSERT_TRUE(std::holds_alternative<mc::ConfigCatalog>(captured.payload));
    EXPECT_TRUE(std::get<mc::ConfigCatalog>(captured.payload).inventory); EXPECT_EQ(fixture.handler->reads.load(), 1U);
}
TEST(ManagerConfigCatalog, ReplyInventoryCannotSubstituteTimeDataWithoutTimeCapability) {
    CatalogTransport fixture; fixture.handler->force_time.store(true); auto settings = fixture.settings();
    settings.enable_config_catalog = true; settings.enable_storage_inventory = true; settings.enable_time_policy_catalog = true;
    mc::Server server(settings); server.start(); DirectCatalogPeer peer(fixture, "catalog");
    mc::HelloRequest hello; hello.supported = {std::string(mc::storage_inventory_v1)};
    ASSERT_TRUE(std::holds_alternative<mc::HelloReply>(peer.exchange(hello).payload));
    const auto denied = peer.exchange(mc::GetConfigCatalog{mc::CatalogOwner::primary, {}, true});
    ASSERT_TRUE(std::holds_alternative<mc::Error>(denied.payload));
    EXPECT_EQ(std::get<mc::Error>(denied.payload).code, ipc::ErrorCode::unsupported_feature);
    EXPECT_EQ(fixture.handler->reads.load(), 1U);
}
}
