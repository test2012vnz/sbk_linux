#include <sbk_edge/runtime/production_runtime.hpp>
#include <sbk_edge/platform/linux/runtime_identity.hpp>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <cerrno>
#include <fstream>
#include <thread>

namespace sbk::edge {
namespace {
using namespace domain;
using namespace std::chrono_literals;
namespace linux_api = platform::linux;

std::shared_ptr<const HardwareProfile> production_profile() {
    std::ifstream input(std::string(SBK_ROOT) + "/tests/fixtures/config/site/lab-2eth.hardware.json");
    auto json = nlohmann::json::parse(input);
    json["environment"] = "production";
    json["rs485_ports"] = nlohmann::json::array();
    json["ethernet_ports"].erase(1);
    return config::HardwareConfigLoader{}.load_profile_text(json.dump()).profile;
}

ResolutionReport report_for(const HardwareInventory& profile) {
    const auto& port = profile.ethernet_ports.front();
    const ResourceKey key{ResourceKind::ethernet, port.id};
    const ResourceSelector selector{ResourceSelectorKind::interface_name, port.selector};
    const LinuxEthernetIdentity identity{4, 100, 3, "22:00:01:02:03:04"};
    const ResourceBinding binding{key, selector, std::string(linux_ethernet_adapter), identity.physical_id(),
        1, SimulationProvenance::none, {}, identity};
    ResolutionReport report;
    report.entries.push_back({key, true, binding.adapter, selector, ResolutionOutcome::resolved, binding.physical_id,
        binding, {}, "/ethernet_ports/0"});
    for (const auto& port_info : profile.peripherals) {
        report.entries.push_back({{*peripheral_kind_from_name(port_info.kind), {}}, false, {}, {},
            ResolutionOutcome::not_declared, {}, {}, {}, "/" + port_info.kind});
    }
    return report;
}

RegistryVersion version() {
    RuntimeEpoch value;
    value.bytes.front() = 99;
    return {value, 1};
}

TEST(ProductionBootstrap, ProductionBindingRequiresExplicitEnvironmentAndExactIdentity) {
    const auto profile = production_profile();
    ASSERT_TRUE(profile);
    auto report = report_for(profile->inventory());
    EXPECT_EQ(build_registry(profile, report, version()).error, RegistryError::invalid_profile);
    EXPECT_TRUE(build_registry(profile, report, version(), Environment::production).successful());
    auto& binding = *report.entries.front().binding;
    const auto original = binding;
    binding.provenance = SimulationProvenance::explicit_catalog;
    EXPECT_EQ(build_registry(profile, report, version(), Environment::production).error, RegistryError::invalid_resolution);
    binding = original;
    binding.linux_ethernet->namespace_inode = 101;
    EXPECT_EQ(build_registry(profile, report, version(), Environment::production).error, RegistryError::invalid_resolution);
    binding = original;
    binding.simulated_link = LinkState::up;
    EXPECT_EQ(build_registry(profile, report, version(), Environment::production).error, RegistryError::invalid_resolution);
}

TEST(ProductionBootstrap, RealCarrierIsSeparateFromProgressAndMustBeRemovedOnFailure) {
    const auto profile = production_profile();
    ASSERT_TRUE(profile);
    const auto report = report_for(profile->inventory());
    const auto registry = build_registry(profile, report, version(), Environment::production);
    ASSERT_TRUE(registry.successful());
    const auto now = std::chrono::steady_clock::now();
    auto update = initial_status(*registry.registry, now);
    update.lifecycle = RuntimeLifecycle::running;
    auto& status = update.resources.front();
    ASSERT_EQ(status.key.kind, ResourceKind::ethernet);
    status.health = ResourceHealth::healthy;
    status.availability = Availability::available;
    status.last_progress_at = now;
    EXPECT_FALSE(build_status_snapshot(*registry.registry, update, 1, now).successful());
    status.ethernet = EthernetObservation{true, LinkState::down};
    ASSERT_TRUE(build_status_snapshot(*registry.registry, update, 1, now).successful());
    status.health = ResourceHealth::failed;
    status.reason = ResourceErrorCode::resource_unavailable;
    update.lifecycle = RuntimeLifecycle::failed;
    EXPECT_FALSE(build_status_snapshot(*registry.registry, update, 2, now).successful());
    status.ethernet.reset();
    EXPECT_TRUE(build_status_snapshot(*registry.registry, update, 2, now).successful());
}

class Entropy final : public linux_api::EntropySource {
public:
    explicit Entropy(bool available_after_retry) : usable_(available_after_retry) {}
    linux_api::EntropyReadResult read(std::span<std::uint8_t> bytes) const noexcept override {
        ++calls;
        if (!usable_ || calls < 3) { return {-1, calls == 1 ? EINTR : EAGAIN}; }
        std::ranges::fill(bytes, 7);
        return {static_cast<std::ptrdiff_t>(bytes.size()), 0};
    }
    mutable unsigned calls{};
private:
    const bool usable_;
};

TEST(ProductionBootstrap, EpochRetryRemainsBoundedAndLabStillFailsFast) {
    const platform::SteadyClock clock;
    auto lab = std::make_shared<Entropy>(true);
    EXPECT_EQ(linux_api::LinuxRuntimeEpochProvider(lab).create({clock, clock.now() + 400ms}).error,
              platform::EpochError::entropy_unavailable);
    EXPECT_EQ(lab->calls, 2U);
    auto production = std::make_shared<Entropy>(true);
    EXPECT_TRUE(linux_api::LinuxRuntimeEpochProvider(production, linux_api::EntropyWaitMode::retry_until_deadline)
        .create({clock, clock.now() + 400ms}).successful());
    EXPECT_EQ(production->calls, 3U);
    auto unavailable = std::make_shared<Entropy>(false);
    EXPECT_EQ(linux_api::LinuxRuntimeEpochProvider(unavailable, linux_api::EntropyWaitMode::retry_until_deadline)
        .create({clock, clock.now() + 35ms}).error, platform::EpochError::deadline_exceeded);
}

TEST(ProductionBootstrap, CancellationInterruptsEntropyBackoff) {
    const platform::SteadyClock clock;
    std::stop_source stop;
    const std::jthread interrupt([&] { std::this_thread::sleep_for(20ms); stop.request_stop(); });
    auto unavailable = std::make_shared<Entropy>(false);
    EXPECT_EQ(linux_api::LinuxRuntimeEpochProvider(unavailable, linux_api::EntropyWaitMode::retry_until_deadline)
        .create({clock, clock.now() + 400ms, stop.get_token()}).error, platform::EpochError::cancelled);
}
}
}  // namespace sbk::edge
