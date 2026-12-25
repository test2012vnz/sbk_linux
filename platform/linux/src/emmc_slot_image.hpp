#pragma once

#include "update_file_support.hpp"
#include <sbk_edge/platform/linux/release_verifier.hpp>
#include <functional>

namespace sbk::edge::platform::linux::emmc_image_detail {

struct Region {
    int fd{-1};
    std::uint64_t offset{}, capacity{};
};

// Keep the immutable source alive through the entire write. Both sources must
// be authenticated and sealed before a caller marks the install as dispatched.
[[nodiscard]] update_file_detail::Fd seal_image(int source, SignedImageDigest,
    update_file_detail::Guard&, const update::UpdateWindow&);

// The caller owns device selection and the durable dispatch record. Regions
// must use the kernel device alignment and must be exclusive to that owner.
void write_image(int sealed_source, SignedImageDigest, Region,
    update_file_detail::Guard&, const update::UpdateWindow&);
[[nodiscard]] update::Digest verify_image(SignedImageDigest, Region,
    update_file_detail::Guard&, const update::UpdateWindow&, const std::function<void()>& progress = {});
[[nodiscard]] EmmcBootJournal read_boot_journal(int fd, update_file_detail::Guard&, const update::UpdateWindow&);
[[nodiscard]] update::Digest hash_boot_journal(const EmmcBootJournal&);
[[nodiscard]] std::optional<update::Digest> consumed_arm_digest(EmmcBootJournal, EmmcBootSelection);
// Writes one sector at a time under the caller's misc lease. An I/O error can
// leave any prefix of the proposed changes durable.
void commit_boot_changes(int fd, EmmcBootJournal expected, std::span<const EmmcBootSectorChange>,
    update_file_detail::Guard&, const update::UpdateWindow&);

} // namespace sbk::edge::platform::linux::emmc_image_detail
