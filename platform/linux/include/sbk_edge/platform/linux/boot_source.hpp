#pragma once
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
struct NorBootPolicy {
    std::string mtd_name;
    std::uint32_t mtd_bytes{}, erase_bytes{}, environment_bytes{}, maximum_attempts{};
    std::uint64_t environment_offset{};
    std::vector<BootRootSlot> slots;
};
[[nodiscard]] bool valid_nor_boot_policy(const NorBootPolicy&) noexcept;
struct LinuxBootFacts {
    update::Identity boot{};
    std::string current_slot, current_bootname, root_serial, mtd_name;
    std::uint32_t root_major{}, root_minor{}, mtd_major{}, mtd_minor{}, mtd_bytes{}, erase_bytes{}, environment_bytes{};
    std::uint64_t environment_offset{};
    std::int64_t sampled_ms{};
    std::vector<std::string> order;
    std::vector<BootAttempt> attempts;
};
class ObservedLinuxBoot;
struct LinuxBootResult {
    ReleaseFilesError error{ReleaseFilesError::none};
    std::shared_ptr<const ObservedLinuxBoot> boot;
};
// Trusted provisioned policy, not candidate/API data. Requires actual NOR char
// device and a block-root sysfs serial; other boot backends remain unsupported.
[[nodiscard]] LinuxBootResult capture_linux_nor_boot(const NorBootPolicy&, const update::UpdateWindow&) noexcept;
// Serial owner only; the clock outlives this view. check never renews its sample.
// Proves kernel/root/environment observations, not signatures or install grants.
class ObservedLinuxBoot final {
public:
    ~ObservedLinuxBoot();
    ObservedLinuxBoot(const ObservedLinuxBoot&) = delete;
    ObservedLinuxBoot& operator=(const ObservedLinuxBoot&) = delete;
    [[nodiscard]] const LinuxBootFacts& facts() const noexcept;
    [[nodiscard]] std::int64_t valid_until_ms() const noexcept;
    [[nodiscard]] ReleaseFilesError check(const update::UpdateWindow&) const noexcept;
private:
    friend LinuxBootResult capture_linux_nor_boot(const NorBootPolicy&, const update::UpdateWindow&) noexcept;
    struct Impl;
    explicit ObservedLinuxBoot(std::unique_ptr<Impl>);
    std::unique_ptr<Impl> impl_;
};
}  // namespace sbk::edge::platform::linux
