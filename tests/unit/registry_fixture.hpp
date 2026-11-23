#pragma once

#include <sbk_edge/config/hardware_loader.hpp>
#include <sbk_edge/platform/hardware_registry_store.hpp>
#include <sbk_edge/platform/mock/mock_resource_backend.hpp>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <stdexcept>

namespace sbk::edge::test {
using namespace domain;
using namespace platform;
using namespace std::chrono_literals;

inline std::filesystem::path fixture_path(const char* name = "lab-1rs485-1eth.hardware.json") {
    return std::filesystem::path(SBK_EDGE_SOURCE_ROOT) / "configs/lab" / name;
}
inline std::string fixture_bytes() {
    std::ifstream input(fixture_path(), std::ios::binary);
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}
class TestClock final : public MonotonicClock {
public:
    TimePoint now() const noexcept override { return TimePoint{} + 10s; }
};
struct RegistryFixture {
    std::shared_ptr<const HardwareProfile> profile;
    std::shared_ptr<const mock::MockResourceCatalog> catalog;
    ResolutionReport report;
    RegistryVersion version;

    explicit RegistryFixture(const char* name = "lab-1rs485-1eth.hardware.json", std::uint8_t epoch = 1) {
        config::HardwareConfigLoader loader;
        auto loaded = loader.load_profile_file(fixture_path(name));
        if (!loaded.valid()) { throw std::runtime_error("Cannot load registry fixture."); }
        profile = std::move(loaded.profile);
        auto modeled = mock::MockResourceCatalog::from_inventory(profile->inventory());
        if (!modeled.valid()) { throw std::runtime_error("Cannot model registry fixture."); }
        catalog = std::move(modeled.catalog);
        TestClock clock;
        report = mock::MockResourceResolver(catalog).resolve(profile->inventory(), {clock, clock.now() + 1s});
        version.epoch.bytes[0] = epoch;
    }
    [[nodiscard]] std::shared_ptr<const HardwareRegistry> registry() const {
        auto result = build_registry(profile, report, version);
        if (!result.successful()) { throw std::runtime_error("Registry fixture did not build."); }
        return std::move(result.registry);
    }
};
inline ResourceResolution& report_entry(ResolutionReport& report, ResourceKind kind, std::string_view id) {
    const auto found = std::find_if(report.entries.begin(), report.entries.end(), [=](const auto& entry) {
        return entry.key.kind == kind && entry.key.id == id;
    });
    if (found == report.entries.end()) { throw std::runtime_error("Report key missing."); }
    return *found;
}
inline StatusUpdate progressed_status(const HardwareRegistry& registry, MonotonicTime now) {
    auto update = initial_status(registry, now);
    update.lifecycle = RuntimeLifecycle::running;
    for (auto& resource : update.resources) {
        const auto* entry = registry.find(resource.key);
        if (entry->outcome == ResolutionOutcome::resolved) {
            resource.availability = Availability::available;
            resource.health = ResourceHealth::healthy;
            resource.last_progress_at = now;
        } else if (entry->outcome == ResolutionOutcome::unresolved) {
            update.lifecycle = RuntimeLifecycle::degraded;
        }
    }
    return update;
}
}  // namespace sbk::edge::test
