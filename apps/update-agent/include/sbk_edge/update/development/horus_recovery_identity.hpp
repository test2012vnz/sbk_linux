#pragma once

#include <sbk_edge/platform/linux/emmc_inactive_install.hpp>
#include <sbk_edge/platform/linux/runtime_sources.hpp>

namespace sbk::edge::update::development {

// Proof for the running recovery ELF. Only the verifier can construct it.
// The verifier uses an authority pinned independently of the recovery media.
class HorusRecoveryIdentity final {
public:
    [[nodiscard]] static std::optional<HorusRecoveryIdentity> verify(std::string_view public_key_pin,
        const platform::linux::LinuxBootFacts&, const UpdateWindow&) noexcept;

    [[nodiscard]] bool matches(const platform::linux::LinuxSystemFacts&, const UpdateWindow&) const noexcept;
    [[nodiscard]] bool accepts(const platform::linux::EmmcRetainedPair&) const noexcept;
    [[nodiscard]] const std::string& manifest_sha256() const noexcept { return manifest_sha256_; }

private:
    HorusRecoveryIdentity() = default;

    Identity boot_{};
    platform::linux::ExecutableFileIdentity executable_{};
    std::string cid_, manifest_sha256_;
    std::uint32_t generation_{};
    std::array<platform::linux::EmmcRetainedSlot, 2> slots_{};
    std::array<std::string, 3> verified_inputs_{};
};

} // namespace sbk::edge::update::development
