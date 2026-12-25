#include <sbk_edge/config/hardware_loader.hpp>
#include <sbk_edge/config/site_config_loader.hpp>
#include <sbk_edge/platform/linux/durable_files.hpp>
#include <sbk_edge/storage/config_branch_registry.hpp>
#include <sbk_edge/storage/storage_inventory.hpp>
#include <nlohmann/json.hpp>
#include <openssl/rand.h>
#include <array>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <unistd.h>

namespace {
using namespace sbk::edge;
using Json = nlohmann::json;

void require(bool value, const char* message) {
    if (!value) { throw std::runtime_error(message); }
}

std::string read(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    require(bool(input), "factory input");
    const auto length = input.tellg();
    require(length > 0 && length <= 1024 * 1024, "factory input size");
    std::string bytes(static_cast<std::size_t>(length), '\0');
    input.seekg(0);
    require(bool(input.read(bytes.data(), static_cast<std::streamsize>(length))), "factory input read");
    return bytes;
}

std::string random_id() {
    std::array<unsigned char, 16> bytes{};
    require(RAND_bytes(bytes.data(), static_cast<int>(bytes.size())) == 1, "factory identity entropy");
    constexpr std::string_view digits = "0123456789abcdef";
    std::string identifier;
    for (const auto byte : bytes) {
        identifier += digits[byte >> 4U];
        identifier += digits[byte & 15U];
    }
    require(identifier.find_first_not_of('0') != identifier.npos, "factory identity entropy");
    return identifier;
}
}

// Offline LAB provisioning. Boot and update grants use their normal issuers.
int main(int argc, char** argv) {
    try {
        const auto mode = argc == 4 ? std::string_view(argv[1]) : std::string_view{};
        const bool wan_bench = mode == "--horus-wan-bench";
        const bool horus = mode == "--horus-ota-bench" || wan_bench;
        require(argc == 1 || horus, "factory invocation");
        const auto uid = horus ? 1101U : 21001U;
        require(::getuid() == uid && ::geteuid() == uid && ::getgid() == uid && ::getegid() == uid,
                "factory Manager identity");
        const std::filesystem::path fixture = horus ? argv[2] : "/lab/tests/fixtures/config/site";
        const std::filesystem::path state = horus ? argv[3] : "/state/cow/manager";
        require(fixture.is_absolute() && state.is_absolute() && fixture.lexically_normal() == fixture &&
            state.lexically_normal() == state && (horus || std::filesystem::is_regular_file("/etc/sbk-cow-rl09-lab")),
            "factory LAB scope");
        const auto hardware = config::HardwareConfigLoader{config::HardwareCapacityProfile::low_memory_256_mib}
            .load_profile_text(read(fixture / (horus ? "hardware.json" : "lab-2eth.hardware.json")));
        for (const auto& issue : hardware.diagnostics) { std::cerr << issue.path << ' ' << issue.message << '\n'; }
        require(hardware.valid(), "factory hardware");
        require(!horus || (hardware.profile->inventory().environment == domain::Environment::lab &&
            hardware.profile->inventory().board.update_platform_id == "horus-r1-ota-bench"), "Horus LAB hardware");
        const auto site = read(fixture / "site.json");
        const auto network = read(fixture / "network-2eth.json");
        const std::array inputs{config::SiteConfigInput{"site.json", site},
                                config::SiteConfigInput{"network.json", network}};
        const auto schema = wan_bench ? config::NetworkSchemaSupport::v1_and_v2 : config::NetworkSchemaSupport::v1_only;
        const auto validated = config::SiteConfigLoader{schema}.load(inputs, hardware.profile);
        require(validated.valid() && (!wan_bench || validated.bundle->network().policy_v2.has_value()), "factory site");
        storage::FileConfigCandidate candidate{hardware.profile->sha256(), {}};
        for (const auto& document : validated.bundle->documents()) {
            candidate.files.push_back({document.name, document.schema_id, document.schema_version, document.bytes});
        }
        auto legacy = platform::linux::open_durable_files(state / "legacy");
        require(legacy.files != nullptr, "factory legacy root");
        storage::FileConfigStore store(std::move(legacy.files));
        const auto identity = [horus](char fixture_digit) { return horus ? random_id() : std::string(32, fixture_digit); };
        const storage::ChangeContext context{identity('7'), storage::ChangeSource::provisioner, identity('8')};
        const auto initialized = store.initialize_audited("local", identity('1'), identity('2'), candidate, identity('3'), context);
        require(initialized.outcome == storage::StoreOutcome::saved && initialized.snapshot, "factory initialize store");
        auto registry_files = platform::linux::open_durable_files(state / "registry");
        require(registry_files.files != nullptr, "factory registry root");
        storage::ConfigBranchRegistry registry(std::move(registry_files.files));
        const storage::ConfigBranchRegistryState initial{identity('5'), identity('6'), identity('4'), initialized.snapshot->version, 1, {}, {}};
        require(registry.initialize(initial).outcome == storage::StoreOutcome::saved, "factory initialize registry");
        const auto inventory = store.inspect_storage(initial.source);
        require(inventory.inventory.has_value(), "factory source inventory");
        const auto& version = initial.source;
        std::cout << Json{{"event", horus ? "horus_factory_manager" : "rl09_factory_manager"}, {"hardware_sha256", hardware.profile->sha256()},
            {"content_sha256", initialized.snapshot->content_digest}, {"inventory_sha256", inventory.inventory->inventory_sha256},
            {"store_format", inventory.inventory->control.format_version},
            {"version", {{"store_id", version.store_id}, {"binding_id", version.binding_id},
                         {"config_epoch", version.config_epoch}, {"revision", std::to_string(version.revision)},
                         {"generation_id", version.generation_id}}}}.dump() << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
