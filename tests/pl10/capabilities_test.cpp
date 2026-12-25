#include <sbk_edge/manager/web/hardware_capabilities.hpp>
#include <sbk_edge/ipc/compatibility.hpp>
#include "ipc/fixture.hpp"
#include <sbk_edge/runtime/lab_runtime.hpp>
#include <nlohmann/json.hpp>
#include <nlohmann/json-schema.hpp>
#include <fstream>
#include <atomic>
#include <thread>
#include <sys/stat.h>

namespace sbk::edge::manager::web::test {
using Json = nlohmann::json;
using namespace domain;

class Capabilities : public ::testing::Test {
protected:
    ipc::Message message = ipc::test::snapshot_reply();
    platform::linux::HostClockSample now;
    void SetUp() override {
        message.header.sampled_ns = 1'000'000'000;
        message.header.deadline_ns = 1'500'000'000;
        now.boot = message.header.host_boot;
        now.namespace_device = *message.header.clock.namespace_device;
        now.namespace_inode = *message.header.clock.namespace_inode;
        now.monotonic_before_ns = now.monotonic_after_ns = now.boottime_ns = message.header.sampled_ns;
        ASSERT_FALSE(ipc::validate_message(message, ipc::Channel::rpc_reply));
    }
    ipc::Snapshot& snapshot() { return std::get<ipc::Snapshot>(message.payload); }
    void configure_linux() {
        message.header.minor = 2;
        snapshot().linux_observer = true;
        snapshot().provenance = {false, false, false};
        for (auto& resource : snapshot().resources) {
            if (resource.key.kind != ResourceKind::rs485 && resource.key.kind != ResourceKind::ethernet) { continue; }
            resource.health = ResourceHealth::not_started;
            resource.last_progress_age_ns.reset();
            resource.simulated_link.reset();
            if (resource.key.kind == ResourceKind::ethernet) {
                resource.admin_up = true;
                resource.observed_carrier = LinkState::down;
            } else { resource.node_present = true; }
        }
    }
    CapabilitiesResponse read() { return project_capabilities(message, now, ipc::ResourceProfile::standard); }
    void error(const char* code) {
        const auto response = read();
        EXPECT_EQ(response.status, 503);
        const auto body = Json::parse(response.body);
        EXPECT_EQ(body.at("error").at("code"), code);
        EXPECT_TRUE(body.at("snapshot").is_null());
    }
};
TEST_F(Capabilities, PreservesIdentityAndExactLargeCounters) {
    snapshot().view.generation = 9'007'199'254'740'993ULL;
    snapshot().status_revision = 9'007'199'254'740'995ULL;
    const auto response = read();
    ASSERT_EQ(response.status, 200);
    const auto body = Json::parse(response.body).at("snapshot");
    EXPECT_EQ(body.at("identity").at("generation"), "9007199254740993");
    EXPECT_EQ(body.at("status_revision"), "9007199254740995");
    EXPECT_EQ(body.at("identity").at("runtime_epoch").get<std::string>().size(), 32);
    EXPECT_EQ(body.at("identity").at("profile_hash").get<std::string>().size(), 64);
    EXPECT_EQ(body.at("ports").size(), 2);
    EXPECT_FALSE(body.contains("port_counts"));
    EXPECT_TRUE(body.at("ports").front().at("status_usable"));
    EXPECT_EQ(response.body.find("/dev/"), std::string::npos);
}
TEST_F(Capabilities, LinuxWireAndSchemaPreserveObservedFieldsWithoutControlReadiness) {
    configure_linux();
    auto encoded = ipc::encode(message, ipc::Channel::rpc_reply);
    ASSERT_TRUE(encoded.successful());
    auto decoded = ipc::decode(*encoded.value, ipc::Channel::rpc_reply);
    ASSERT_TRUE(decoded.successful());
    EXPECT_TRUE(std::get<ipc::Snapshot>(decoded.value->payload).linux_observer);
    const auto response = project_capabilities(*decoded.value, now, ipc::ResourceProfile::standard, CapabilitiesSource::linux_observer);
    ASSERT_EQ(response.status, 200);
    std::ifstream input(std::string(SBK_EDGE_SOURCE_ROOT) + "/schemas/api/hardware-capabilities-v2.schema.json");
    ASSERT_TRUE(input.good());
    nlohmann::json_schema::json_validator validator;
    validator.set_root_schema(Json::parse(input));
    auto body = Json::parse(response.body);
    EXPECT_NO_THROW((void)validator.validate(body));
    EXPECT_NO_THROW((void)validator.validate(Json::parse(capabilities_unavailable("source_unavailable", CapabilitiesSource::linux_observer).body)));
    EXPECT_EQ(body["snapshot"]["ports"][0]["carrier"], "down");
    EXPECT_EQ(body["snapshot"]["ports"][0]["admin_up"], true);
    EXPECT_EQ(body["snapshot"]["ports"][1]["node_present"], true);
    body["snapshot"]["provenance"]["ready_for_control"] = true;
    EXPECT_THROW((void)validator.validate(body), std::exception);
}
TEST_F(Capabilities, LinuxObservationExpiresBeforeSnapshotAndRejectsWrongProvenance) {
    const auto v1 = message;
    configure_linux();
    error("upstream_invalid");  // Explicit v1 projector cannot reinterpret a Linux sample.
    EXPECT_EQ(project_capabilities(v1, now, ipc::ResourceProfile::standard, CapabilitiesSource::linux_observer).status, 503);
    auto downgraded = message;
    downgraded.header.minor = 1;
    EXPECT_TRUE(ipc::validate_message(downgraded, ipc::Channel::rpc_reply));
    auto& port = *std::ranges::find_if(snapshot().resources, [](const auto& row) { return row.key.kind == ResourceKind::ethernet; });
    port.observed_carrier.reset();
    EXPECT_TRUE(ipc::validate_message(message, ipc::Channel::rpc_reply));
    port.observed_carrier = LinkState::down;
    now.monotonic_before_ns += 610'000'000;
    now.monotonic_after_ns += 610'000'000;
    auto response = project_capabilities(message, now, ipc::ResourceProfile::low_memory_256_mib, CapabilitiesSource::linux_observer);
    ASSERT_EQ(response.status, 200);
    auto row = Json::parse(response.body)["snapshot"]["ports"][0];
    EXPECT_FALSE(row["status_usable"].get<bool>());
    EXPECT_EQ(row["carrier"], "unknown");
    EXPECT_TRUE(row["admin_up"].is_null());
    now.monotonic_before_ns += 400'000'000;
    now.monotonic_after_ns += 400'000'000;
    response = project_capabilities(message, now, ipc::ResourceProfile::standard, CapabilitiesSource::linux_observer);
    EXPECT_EQ(response.status, 503);
    EXPECT_EQ(Json::parse(response.body)["error"]["code"], "snapshot_stale");
}
TEST(PortProtocol, RequiresMinorTwoAndExplicitFeatureOnBothPeers) {
    const std::string full(ipc::feature_id::snapshot_full), linux_ports(ipc::feature_id::linux_ports_read);
    ipc::HelloRequest legacy;
    legacy.supported_features = {full};
    ipc::HelloRequest native;
    native.max_minor = 2;
    native.supported_features = native.required_features = {full, linux_ports};
    const auto catalog = ipc::runtime_read_features();
    EXPECT_FALSE(ipc::negotiate(legacy, {native, catalog, "lab"}).successful());
    EXPECT_FALSE(ipc::negotiate(native, {legacy, catalog, "lab"}).successful());
    const auto result = ipc::negotiate(native, {native, catalog, "lab"});
    ASSERT_TRUE(result.successful());
    EXPECT_EQ(result.value->selected_minor, 2);
    EXPECT_TRUE(ipc::negotiate(legacy, {legacy, catalog, "lab"}).successful());
}
TEST(PortProtocol, ProductionSelectsMinorThreeOnlyWithProductionFeature) {
    const std::string full(ipc::feature_id::snapshot_full);
    const std::string production(ipc::feature_id::production_ports_read);
    ipc::HelloRequest native;
    native.max_minor = 3;
    native.supported_features = native.required_features = {full, production};
    ipc::HelloRequest observer;
    observer.max_minor = 2;
    observer.supported_features = observer.required_features = {full, std::string(ipc::feature_id::linux_ports_read)};
    const auto catalog = ipc::runtime_read_features();
    EXPECT_FALSE(ipc::negotiate(observer, {native, catalog, "production"}).successful());
    EXPECT_FALSE(ipc::negotiate(native, {observer, catalog, "observer"}).successful());
    const auto active = ipc::negotiate(native, {native, catalog, "production"});
    ASSERT_TRUE(active.successful());
    EXPECT_EQ(active.value->selected_minor, 3);
}
TEST_F(Capabilities, ProductionNeedsMinorThreeAndCannotRebrandLabData) {
    auto& snap = snapshot();
    std::erase_if(snap.resources, [](const auto& row) { return row.key.kind != ResourceKind::ethernet; });
    auto& port = snap.resources.front();
    port.required = true;
    port.simulated_link.reset();
    port.admin_up = true;
    port.observed_carrier = LinkState::down;
    snap.production_ports = true;
    snap.provenance = {false, false, false};
    message.header.minor = 3;
    ASSERT_FALSE(ipc::validate_message(message, ipc::Channel::rpc_reply));
    const auto encoded = ipc::encode(message, ipc::Channel::rpc_reply);
    ASSERT_TRUE(encoded.successful());
    const auto decoded = ipc::decode(*encoded.value, ipc::Channel::rpc_reply);
    ASSERT_TRUE(decoded.successful());
    EXPECT_EQ(read().status, 503);
    message.header.minor = 2;
    EXPECT_TRUE(ipc::validate_message(message, ipc::Channel::rpc_reply));
    message.header.minor = 3;
    snap.linux_observer = true;
    EXPECT_TRUE(ipc::validate_message(message, ipc::Channel::rpc_reply));
    snap.linux_observer = false;
    const auto read_production = [&] {
        return project_capabilities(message, now, ipc::ResourceProfile::low_memory_256_mib, CapabilitiesSource::production_runtime);
    };
    const auto fresh = read_production();
    ASSERT_EQ(fresh.status, 200);
    auto body = Json::parse(fresh.body);
    std::ifstream schema(std::string(SBK_EDGE_SOURCE_ROOT) + "/schemas/api/hardware-capabilities-v3.schema.json");
    ASSERT_TRUE(schema.good());
    nlohmann::json_schema::json_validator validator;
    validator.set_root_schema(Json::parse(schema));
    EXPECT_NO_THROW((void)validator.validate(body));
    EXPECT_EQ(body["snapshot"]["ports"][0]["carrier"], "down");
    EXPECT_EQ(body["snapshot"]["ports"][0]["identity_verified"], true);
    now.monotonic_before_ns += 610'000'000;
    now.monotonic_after_ns += 610'000'000;
    const auto stale = read_production();
    ASSERT_EQ(stale.status, 200);
    body = Json::parse(stale.body);
    EXPECT_NO_THROW((void)validator.validate(body));
    EXPECT_EQ(body["snapshot"]["ports"][0]["carrier"], "unknown");
    EXPECT_EQ(body["snapshot"]["ports"][0]["identity_verified"], false);
    EXPECT_TRUE(body["snapshot"]["ports"][0]["admin_up"].is_null());
    now.monotonic_before_ns += 400'000'000;
    now.monotonic_after_ns += 400'000'000;
    EXPECT_EQ(Json::parse(read_production().body)["error"]["code"], "snapshot_stale");
}
TEST_F(Capabilities, HorusUartRequiresMinorFourAndMasksExpiredMetadata) {
    auto& snap = snapshot();
    std::erase_if(snap.resources, [](const auto& row) { return row.key.kind != ResourceKind::ethernet; });
    auto& ethernet = snap.resources.front();
    ethernet.required = true;
    ethernet.simulated_link.reset();
    ethernet.admin_up = true;
    ethernet.observed_carrier = LinkState::down;
    auto serial = ethernet;
    serial.key = {ResourceKind::rs485, "rs485_horus"};
    serial.admin_up.reset();
    serial.observed_carrier.reset();
    serial.node_present = true;
    snap.resources.push_back(serial);
    snap.production_ports = true;
    snap.provenance = {false, false, false};
    message.header.minor = 3;
    EXPECT_TRUE(ipc::validate_message(message, ipc::Channel::rpc_reply));
    message.header.minor = 4;
    const auto encoded = ipc::encode(message, ipc::Channel::rpc_reply);
    ASSERT_TRUE(encoded.successful());
    const auto decoded = ipc::decode(*encoded.value, ipc::Channel::rpc_reply);
    ASSERT_TRUE(decoded.successful());
    EXPECT_NE(project_capabilities(message, now, ipc::ResourceProfile::standard,
                                   CapabilitiesSource::production_runtime).status, 200);
    std::ifstream schema(std::string(SBK_EDGE_SOURCE_ROOT) + "/schemas/api/hardware-capabilities-v4.schema.json");
    ASSERT_TRUE(schema.good());
    nlohmann::json_schema::json_validator validator;
    validator.set_root_schema(Json::parse(schema));
    const auto read_uart = [&] {
        return Json::parse(project_capabilities(*decoded.value, now, ipc::ResourceProfile::standard,
                                                CapabilitiesSource::production_uart).body);
    };
    auto body = read_uart();
    EXPECT_NO_THROW((void)validator.validate(body));
    const auto& ports = body["snapshot"]["ports"];
    ASSERT_EQ(ports.size(), 2U);
    ASSERT_EQ(ports[1]["node_present"], true);
    EXPECT_TRUE(ports[1]["admin_up"].is_null());
    body["snapshot"]["ports"][1]["admin_up"] = true;
    EXPECT_THROW((void)validator.validate(body), std::exception);
    now.monotonic_before_ns += 610'000'000;
    now.monotonic_after_ns += 610'000'000;
    body = read_uart();
    EXPECT_NO_THROW((void)validator.validate(body));
    EXPECT_TRUE(body["snapshot"]["ports"][1]["node_present"].is_null());
    EXPECT_EQ(body["snapshot"]["ports"][1]["identity_verified"], false);
}
TEST(PortProtocol, RevocationRejectsCachedAndPreparedProductionReplies) {
    using namespace std::chrono_literals;
    ::umask(0177);
    char pattern[] = "/tmp/sbk-pl10-prod-XXXXXX";
    ASSERT_NE(::mkdtemp(pattern), nullptr);
    struct TemporaryDirectory {
        std::filesystem::path path;
        ~TemporaryDirectory() { std::error_code failure; std::filesystem::remove_all(path, failure); }
    } temp{pattern};
    ASSERT_EQ(::chmod(temp.path.c_str(), 0700), 0);
    const auto socket = temp.path / "rpc", keys = temp.path / "keys";
    std::filesystem::create_directory(socket);
    std::filesystem::create_directory(keys);
    ASSERT_EQ(::chmod(socket.c_str(), 0700), 0);
    ASSERT_EQ(::chmod(keys.c_str(), 0700), 0);
    ipc::create_lab_keypair(keys, "server");
    ipc::create_lab_keypair(keys, "manager");

    std::ifstream fixture(std::string(SBK_EDGE_SOURCE_ROOT) + "/tests/fixtures/config/site/lab-2eth.hardware.json");
    auto hardware = Json::parse(fixture);
    hardware["environment"] = "production";
    hardware["rs485_ports"] = Json::array();
    hardware["ethernet_ports"].erase(1);
    const auto loaded = config::HardwareConfigLoader{}.load_profile_text(hardware.dump());
    ASSERT_TRUE(loaded.valid());
    const auto& inventory = loaded.profile->inventory();
    const ResourceKey key{ResourceKind::ethernet, inventory.ethernet_ports.front().id};
    const ResourceSelector selector{ResourceSelectorKind::interface_name, inventory.ethernet_ports.front().selector};
    const LinuxEthernetIdentity identity{1, 2, 3, "22:00:01:02:03:04"};
    const ResourceBinding binding{key, selector, std::string(linux_ethernet_adapter), identity.physical_id(),
        1, SimulationProvenance::none, {}, identity};
    ResolutionReport report;
    report.entries.push_back({key, true, binding.adapter, selector, ResolutionOutcome::resolved,
        binding.physical_id, binding, {}, "/ethernet_ports/0"});
    for (const auto& port : inventory.peripherals) {
        report.entries.push_back({{*peripheral_kind_from_name(port.kind), {}}, false, {}, {},
            ResolutionOutcome::not_declared, {}, {}, {}, "/" + port.kind});
    }
    RegistryVersion version;
    version.epoch.bytes.front() = 1;
    const auto registry = build_registry(loaded.profile, report, version, Environment::production);
    ASSERT_TRUE(registry.successful());
    platform::HardwareRegistryStore store;
    const auto now = std::chrono::steady_clock::now();
    auto update = initial_status(*registry.registry, now);
    update.lifecycle = RuntimeLifecycle::running;
    auto& eth = update.resources.front();
    eth.availability = Availability::available;
    eth.health = ResourceHealth::healthy;
    eth.last_progress_at = now;
    eth.ethernet = EthernetObservation{true, LinkState::up};
    ASSERT_FALSE(store.publish_initial(registry.registry, update, now));

    // Gate starts closed, then admits one full request. The next request is
    // allowed through admission once and is revoked before its cached reply.
    std::atomic<int> allowances{0};
    ipc::QueryServerOptions service;
    service.endpoint_directory = socket;
    service.secret_key_file = keys / "server.secret";
    service.peers = {{keys / "manager.public", "p3-test"}};
    service.runtime.production_ports = [&] {
        return allowances.fetch_sub(1) > 0 ? store.acquire() : nullptr;
    };
    ipc::QueryServer server(std::move(service));
    server.start();
    ipc::QueryClientOptions options{socket, keys / "manager.secret", keys / "manager.public", keys / "server.public", {}};
    options.require_production_ports = true;
    ipc::QueryClient client(std::move(options));
    const auto query = [&] { return client.query(ipc::Query::snapshot, std::chrono::steady_clock::now() + 350ms); };
    const auto unavailable = [](const ipc::QueryResult& result) {
        return result.successful() && std::get_if<ipc::ErrorPayload>(&result.message->payload) &&
            std::get<ipc::ErrorPayload>(result.message->payload).code == ipc::ErrorCode::view_unavailable;
    };
    EXPECT_TRUE(unavailable(query()));
    allowances.store(5);
    auto live = query();
    ASSERT_TRUE(live.successful());
    ASSERT_TRUE(std::holds_alternative<ipc::Snapshot>(live.message->payload));
    const auto recorded = std::chrono::steady_clock::now() + 40ms;
    while (server.metrics().captures == 0 && std::chrono::steady_clock::now() < recorded) {
        std::this_thread::sleep_for(1ms);
    }
    const auto captures = server.metrics().captures;
    ASSERT_GT(captures, 0U);
    allowances.store(1);
    EXPECT_TRUE(unavailable(query()));
    EXPECT_EQ(server.metrics().captures, captures);
    EXPECT_TRUE(unavailable(query()));
}
TEST_F(Capabilities, PublishedSchemaMatchesSnapshotAndUnavailable) {
    std::ifstream input(std::string(SBK_EDGE_SOURCE_ROOT) + "/schemas/api/hardware-capabilities-v1.schema.json");
    ASSERT_TRUE(input.good());
    nlohmann::json_schema::json_validator validator;
    validator.set_root_schema(Json::parse(input));
    auto body = Json::parse(read().body);
    EXPECT_NO_THROW((void)validator.validate(body));
    EXPECT_NO_THROW((void)validator.validate(Json::parse(capabilities_unavailable("snapshot_stale").body)));
    body["snapshot"]["identity"]["generation"] = 9007199254740993ULL;
    EXPECT_THROW((void)validator.validate(body), std::exception);
    body = Json::parse(read().body);
    body["snapshot"]["ports"][0]["secret"] = "must-not-export";
    EXPECT_THROW((void)validator.validate(body), std::exception);
}
TEST_F(Capabilities, AgesRepeatedReadsWithoutResealing) {
    const auto first = Json::parse(read().body).at("snapshot");
    now.monotonic_before_ns += 100'000'000;
    now.monotonic_after_ns += 100'000'000;
    const auto second = Json::parse(read().body).at("snapshot");
    EXPECT_EQ(std::stoll(second.at("age_ns").get<std::string>()) - std::stoll(first.at("age_ns").get<std::string>()), 100'000'000);
    EXPECT_EQ(first.at("sequence"), second.at("sequence"));
}
TEST_F(Capabilities, RejectsExpiredSnapshot) {
    now.monotonic_before_ns += 1'000'000'000;
    now.monotonic_after_ns += 1'000'000'000;
    error("snapshot_stale");
}
TEST_F(Capabilities, ProgressStaleWhileSnapshotFreshKeepsObservedState) {
    now.monotonic_before_ns += 650'000'000;
    now.monotonic_after_ns += 650'000'000;
    const auto response = read();
    ASSERT_EQ(response.status, 200);
    const auto port = Json::parse(response.body).at("snapshot").at("ports").front();
    EXPECT_EQ(port.at("health"), "healthy");
    EXPECT_FALSE(port.at("status_usable"));
}
TEST_F(Capabilities, EmptyPortsAreDifferentFromUnavailable) {
    auto& resources = snapshot().resources;
    std::erase_if(resources, [](const auto& r) { return r.key.kind == ResourceKind::rs485 || r.key.kind == ResourceKind::ethernet; });
    ASSERT_EQ(read().status, 200);
    EXPECT_TRUE(Json::parse(read().body).at("snapshot").at("ports").empty());
    EXPECT_TRUE(Json::parse(capabilities_unavailable("runtime_unavailable").body).at("snapshot").is_null());
}
TEST_F(Capabilities, OptionalUnresolvedKeepsNullProgressAndReason) {
    auto& port = snapshot().resources.front();
    port.required = false;
    port.resolution = ResolutionOutcome::unresolved;
    port.resolution_reason = ResourceErrorCode::resource_unavailable;
    port.availability = Availability::unavailable;
    port.health = ResourceHealth::failed;
    port.status_reason = port.resolution_reason;
    port.last_progress_age_ns.reset();
    port.simulated_link.reset();
    snapshot().lifecycle = RuntimeLifecycle::degraded;
    ASSERT_EQ(read().status, 200);
    const auto ports = Json::parse(read().body).at("snapshot").at("ports");
    const auto found = std::find_if(ports.begin(), ports.end(), [&](const auto& p) { return p.at("id") == port.key.id; });
    ASSERT_NE(found, ports.end());
    EXPECT_TRUE(found->at("last_progress_age_ns").is_null());
    EXPECT_FALSE(found->at("status_usable"));
    EXPECT_EQ(found->at("resolution_reason"), "resource_unavailable");
}
TEST_F(Capabilities, TerminalSnapshotRemainsObservable) {
    snapshot().lifecycle = RuntimeLifecycle::stopped;
    for (auto& resource : snapshot().resources) {
        if (resource.key.kind == ResourceKind::rs485 || resource.key.kind == ResourceKind::ethernet) { resource.health = ResourceHealth::stopped; }
    }
    ASSERT_EQ(read().status, 200);
    const auto data = Json::parse(read().body).at("snapshot");
    EXPECT_EQ(data.at("lifecycle"), "stopped");
    EXPECT_FALSE(data.at("ports").front().at("status_usable"));
}
TEST_F(Capabilities, RejectsDuplicateIdsAndUnknownEnums) {
    const auto original = snapshot();
    snapshot().resources.push_back(snapshot().resources.front());
    error("upstream_invalid");
    snapshot() = original;
    snapshot().resources.front().health = static_cast<ResourceHealth>(123);
    error("upstream_invalid");
}
TEST_F(Capabilities, RejectsClockAndNamespaceChanges) {
    ++now.namespace_inode;
    error("clock_unavailable");
    --now.namespace_inode;
    ++now.boot[0];
    error("clock_unavailable");
}
TEST_F(Capabilities, RejectsFutureSamplesAndOverflow) {
    --now.monotonic_before_ns;
    --now.monotonic_after_ns;
    error("upstream_invalid");
    ++now.monotonic_before_ns;
    ++now.monotonic_after_ns;
    snapshot().snapshot_age_ns = std::numeric_limits<std::int64_t>::max();
    error("upstream_invalid");
}
TEST_F(Capabilities, AcceptsSmallSnapshotUnderLowMemoryCap) {
    const auto response = project_capabilities(message, now, ipc::ResourceProfile::low_memory_256_mib);
    EXPECT_EQ(response.status, 200);
    EXPECT_LT(response.body.size(), 32U * 1024U);
}
TEST_F(Capabilities, MaximumInventoryIsAtomicWhenLowMemoryResponseOverflows) {
    auto& resources = snapshot().resources;
    auto model = resources.front();
    std::erase_if(resources, [](const auto& r) { return r.key.kind == ResourceKind::rs485 || r.key.kind == ResourceKind::ethernet; });
    for (const auto kind : {ResourceKind::rs485, ResourceKind::ethernet}) {
        for (unsigned number = 0; number < 64; ++number) {
            auto resource = model;
            resource.key = {kind, std::string(kind == ResourceKind::rs485 ? "serial_" : "ethernet_") + std::to_string(number)};
            resource.simulated_link.reset();
            resources.push_back(std::move(resource));
        }
    }
    ASSERT_FALSE(ipc::validate_message(message, ipc::Channel::rpc_reply));
    const auto standard = read();
    ASSERT_EQ(standard.status, 200);
    EXPECT_EQ(Json::parse(standard.body).at("snapshot").at("ports").size(), 128);
    const auto limited = project_capabilities(message, now, ipc::ResourceProfile::low_memory_256_mib);
    EXPECT_EQ(limited.status, 503);
    EXPECT_EQ(Json::parse(limited.body).at("error").at("code"), "response_limit");
    EXPECT_TRUE(Json::parse(limited.body).at("snapshot").is_null());
}

class ReaderClock final : public platform::linux::HostClockSource {
public:
    std::atomic<bool> fault{false};
    std::optional<platform::linux::HostClockSample> sample() const noexcept override {
        auto value = native.sample();
        if (value && fault) { value->boottime_ns += 100'000'000; }
        return value;
    }
private:
    platform::linux::LinuxHostClock native;
};
class CapabilitiesReader : public ::testing::Test {
protected:
    std::filesystem::path root, endpoint, keys;
    runtime::LabRuntime runtime;
    std::unique_ptr<ipc::QueryServer> server;
    std::shared_ptr<ReaderClock> clock = std::make_shared<ReaderClock>();
    std::unique_ptr<HardwareCapabilities> reader;
    void SetUp() override {
        ::umask(0177);
        char pattern[] = "/tmp/sbk-pl10-reader-XXXXXX";
        const auto created = ::mkdtemp(pattern);
        ASSERT_NE(created, nullptr);
        root = created;
        ASSERT_EQ(::chmod(root.c_str(), 0700), 0);
        endpoint = root / "rpc";
        keys = root / "keys";
        std::filesystem::create_directory(endpoint);
        std::filesystem::create_directory(keys);
        ASSERT_EQ(::chmod(endpoint.c_str(), 0700), 0);
        ASSERT_EQ(::chmod(keys.c_str(), 0700), 0);
        ipc::create_lab_keypair(keys, "server");
        ipc::create_lab_keypair(keys, "allowed");
        ipc::QueryServerOptions options;
        options.endpoint_directory = endpoint;
        options.secret_key_file = keys / "server.secret";
        options.peers = {{keys / "allowed.public", "manager-pl10", true}};
        options.runtime = {[this] { return runtime.view(); }, [this] { return runtime.diagnostics(); }};
        server = std::make_unique<ipc::QueryServer>(std::move(options));
        server->start();
        ASSERT_TRUE(runtime.start(sbk::edge::test::fixture_path()).successful());
        reader = std::make_unique<HardwareCapabilities>(ipc::QueryClientOptions{
            endpoint, keys / "allowed.secret", keys / "allowed.public", keys / "server.public", clock});
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (reader->read().status != 200 && std::chrono::steady_clock::now() < end) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        ASSERT_EQ(reader->read().status, 200);
    }
    void TearDown() override {
        if (reader) { reader->stop(); }
        if (server) { server->stop(); }
        EXPECT_TRUE(runtime.stop());
        if (root.parent_path() == "/tmp" && root.filename().string().starts_with("sbk-pl10-reader-")) {
            std::filesystem::remove_all(root);
        }
    }
};
TEST_F(CapabilitiesReader, GetterClockFaultLatchesAndStopIsFinite) {
    clock->fault = true;
    EXPECT_EQ(Json::parse(reader->read().body).at("error").at("code"), "clock_unavailable");
    clock->fault = false;
    EXPECT_EQ(Json::parse(reader->read().body).at("error").at("code"), "clock_unavailable");
    const auto start = std::chrono::steady_clock::now();
    reader->stop();
    EXPECT_LT(std::chrono::steady_clock::now() - start, std::chrono::seconds(1));
    EXPECT_EQ(Json::parse(reader->read().body).at("error").at("code"), "shutting_down");
}
TEST_F(CapabilitiesReader, ImmutableReadsCanRaceWithStop) {
    std::atomic<unsigned> invalid{0};
    std::vector<std::jthread> threads;
    for (unsigned i = 0; i < 4; ++i) {
        threads.emplace_back([&] {
            for (unsigned read = 0; read < 100; ++read) {
                const auto response = reader->read();
                if (response.status != 200 && response.status != 503) { ++invalid; }
            }
        });
    }
    reader->stop();
    threads.clear();
    EXPECT_EQ(invalid, 0U);
    EXPECT_EQ(reader->read().status, 503);
}
}  // namespace sbk::edge::manager::web::test
