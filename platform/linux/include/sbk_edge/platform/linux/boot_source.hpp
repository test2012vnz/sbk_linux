#pragma once
#include <sbk_edge/platform/linux/durable_files.hpp>
#include <sbk_edge/platform/linux/emmc_boot_state.hpp>
#include <sbk_edge/platform/linux/runtime_sources.hpp>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace sbk::edge::platform::linux {
struct BootAttempt {
    std::string bootname;
    std::uint32_t remaining{};
    bool operator==(const BootAttempt&) const = default;
};
// Whitelisted observations only. CRC is corruption detection, not authentication.
struct UBootVariables {
    std::vector<std::string> order;
    std::vector<BootAttempt> attempts; // All configured bootnames, including disabled ones.
};
[[nodiscard]] std::optional<UBootVariables> parse_uboot_environment(std::string_view,
    std::span<const std::string> slots, std::uint32_t maximum_attempts) noexcept;
struct BootRootSlot { std::string id, bootname, serial; };
struct BootSlotDevice { std::string slot; ConfigBranchSlotDevice device; };
struct NorBootPolicy {
    std::string mtd_name;
    std::uint32_t mtd_bytes{}, erase_bytes{}, environment_bytes{}, maximum_attempts{};
    std::uint64_t environment_offset{};
    std::vector<BootRootSlot> slots;
};
[[nodiscard]] bool valid_nor_boot_policy(const NorBootPolicy&) noexcept;
struct EmmcBootPartition {
    std::uint32_t number{};
    std::uint64_t start_sector{}, sectors{}; // Linux sysfs uses 512-byte sectors.
    bool operator==(const EmmcBootPartition&) const = default;
};
struct EmmcSlotLayout {
    std::string id;
    EmmcBootPartition fit, rootfs;
    bool operator==(const EmmcSlotLayout&) const = default;
};
struct EmmcBootPolicy {
    EmmcBootPartition misc;
    std::array<EmmcSlotLayout, 2> slots; // A, B in firmware boot order.
};
struct EmmcStorageVolume {
    EmmcBootPartition partition;
    std::filesystem::path mount;
};
[[nodiscard]] bool valid_emmc_boot_policy(const EmmcBootPolicy&) noexcept;
struct EmmcBootFacts {
    EmmcBootSelection selection;
    EmmcBootState state;
    std::array<ConfigBranchSlotDevice, 2> rootfs, fit;
    std::array<EmmcSlotLayout, 2> slots;
    ConfigBranchSlotDevice misc;
    update::Digest journal_sha256{};
    std::string disk_name;
};
struct LinuxBootFacts {
    update::Identity boot{};
    std::string current_slot, current_bootname, root_serial, mtd_name;
    std::uint32_t root_major{}, root_minor{}, mtd_major{}, mtd_minor{}, mtd_bytes{}, erase_bytes{}, environment_bytes{};
    std::uint64_t environment_offset{};
    std::int64_t sampled_ms{};
    std::vector<std::string> order;
    std::vector<BootAttempt> attempts;
    std::optional<EmmcBootFacts> emmc;
};
class ObservedLinuxBoot;
struct LinuxBootResult {
    ReleaseFilesError error{ReleaseFilesError::none};
    std::shared_ptr<const ObservedLinuxBoot> boot;
};
// Trusted provisioned policy, not candidate/API data. Requires actual NOR char
// device and a block-root sysfs serial.
[[nodiscard]] LinuxBootResult capture_linux_nor_boot(const NorBootPolicy&, const update::UpdateWindow&) noexcept;
// Binds the running read-only SquashFS root and two FIT/rootfs pairs to
// the same MMC device as the protected Horus misc boot records.
[[nodiscard]] LinuxBootResult capture_linux_emmc_boot(const EmmcBootPolicy&, const update::UpdateWindow&) noexcept;
// Checks a complete writable ext4 mount on a named partition of the measured
// running eMMC. Missing mounts and substitute volumes fail closed.
[[nodiscard]] bool check_emmc_storage_volume(const ObservedLinuxBoot&, const EmmcStorageVolume&,
    const update::UpdateWindow&) noexcept;
// Horus factory uses the same UUID for GPT p10 and its ext4 filesystem.
// Returns a persistent inode namespace plus this boot's live mount identity.
[[nodiscard]] std::optional<EmmcArchiveIdentity> capture_emmc_archive_identity(const ObservedLinuxBoot&,
    const EmmcStorageVolume&, std::string_view uuid, const update::UpdateWindow&) noexcept;
// Serial owner only; the clock outlives this view. check never renews its sample.
// Proves kernel, root and boot-state observations. Signatures and install grants
// are verified independently.
class ObservedLinuxBoot final {
public:
    ~ObservedLinuxBoot();
    ObservedLinuxBoot(const ObservedLinuxBoot&) = delete;
    ObservedLinuxBoot& operator=(const ObservedLinuxBoot&) = delete;
    [[nodiscard]] const LinuxBootFacts& facts() const noexcept;
    [[nodiscard]] std::int64_t valid_until_ms() const noexcept;
    [[nodiscard]] ReleaseFilesError check(const update::UpdateWindow&) const noexcept;
    // Compares a measured filesystem device against the kernel device policy
    // used to capture this view.
    [[nodiscard]] ReleaseFilesError check_slot_device(std::string_view logical_slot, ConfigBranchSlotDevice,
        const update::UpdateWindow&) const noexcept;
    // Brackets a bounded set with two complete boot checks and keeps the
    // original observation deadline.
    [[nodiscard]] ReleaseFilesError check_slot_devices(std::span<const BootSlotDevice>,
        const update::UpdateWindow&) const noexcept;
private:
    friend LinuxBootResult capture_linux_nor_boot(const NorBootPolicy&, const update::UpdateWindow&) noexcept;
    friend LinuxBootResult capture_linux_emmc_boot(const EmmcBootPolicy&, const update::UpdateWindow&) noexcept;
    struct Impl;
    explicit ObservedLinuxBoot(std::unique_ptr<Impl>);
    std::unique_ptr<Impl> impl_;
};
}  // namespace sbk::edge::platform::linux
