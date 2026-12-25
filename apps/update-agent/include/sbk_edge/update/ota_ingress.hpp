#pragma once

#include <sbk_edge/platform/linux/ota_staging.hpp>
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <string_view>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/types.h>

namespace sbk::edge::update::ingress {
inline constexpr std::uint64_t maximum_bytes = 512ULL * 1024 * 1024;
inline constexpr auto transfer_timeout = std::chrono::minutes(5);
inline constexpr auto idle_timeout = std::chrono::seconds(5);
// A download of known size may take longer than the flat transfer_timeout, so a
// slow but steady link can finish. The idle timeout still stops a stalled one.
// Floor transfer_timeout, 128 KiB/s minimum rate, ceiling one hour.
[[nodiscard]] constexpr std::chrono::seconds transfer_budget(std::uint64_t bytes) noexcept {
    constexpr std::uint64_t minimum_rate = 128ULL * 1024U;
    constexpr std::int64_t ceiling = 3600;
    const std::int64_t base = std::chrono::duration_cast<std::chrono::seconds>(transfer_timeout).count();
    const auto needed = static_cast<std::int64_t>(std::min<std::uint64_t>(bytes / minimum_rate + 1U, ceiling));
    return std::chrono::seconds(std::max<std::int64_t>(base, needed));
}
// Free space the staging filesystem must keep after an artifact so a staging
// upload cannot starve other writers on a shared partition: 5% of the
// filesystem, at least 1 MiB and at most 32 MiB.
[[nodiscard]] constexpr std::uint64_t staging_reserve(std::uint64_t filesystem_bytes) noexcept {
    constexpr std::uint64_t minimum = 1ULL << 20U, maximum = 32ULL << 20U;
    return std::clamp<std::uint64_t>(filesystem_bytes / 20U, minimum, maximum);
}
static_assert(transfer_budget(0) == std::chrono::seconds(300));
static_assert(transfer_budget(300ULL * 1024 * 1024) == std::chrono::seconds(2401));
static_assert(transfer_budget(maximum_bytes) == std::chrono::seconds(3600));
static_assert(staging_reserve(0) == (1ULL << 20U));
static_assert(staging_reserve(56ULL * 1024 * 1024) == 56ULL * 1024 * 1024 / 20U);
static_assert(staging_reserve(1024ULL * 1024 * 1024) == (32ULL << 20U));
inline constexpr char complete_marker = '\1';
inline constexpr std::size_t maximum_header = 110;
inline constexpr std::string_view status_prefix = "status ";
enum class ReceiptPhase : std::uint8_t { installed = 32, confirmed, rolled_back };
[[nodiscard]] const char* receipt_name(std::uint8_t code) noexcept;
[[nodiscard]] std::optional<ReceiptPhase> read_root_result(platform::DurableFiles&,
    const platform::linux::ArtifactIdentity&);

// Private Linux socket protocol, used only by the two provisioned service UIDs.
// ASCII job, SHA-256 and bytes, then a LF, exact body, and completion marker.
[[nodiscard]] std::optional<Identity> job_identity(std::string_view job);
[[nodiscard]] std::optional<platform::linux::ArtifactIdentity> identity(
    std::string_view job, std::string_view sha256, std::string_view length);
[[nodiscard]] std::optional<platform::linux::ArtifactIdentity> identity(std::string_view header);
[[nodiscard]] std::optional<socklen_t> socket_address(std::string_view name, sockaddr_un& address) noexcept;
[[nodiscard]] bool peer_is(int fd, uid_t uid) noexcept;
[[nodiscard]] const char* error_name(platform::linux::StagingError) noexcept;

// Optional, single-job transfer history in a provisioned staging sibling.
// The caller holds the staging owner lock before opening or updating it.
struct TransferRecord {
    platform::linux::ArtifactIdentity artifact;
    std::optional<platform::linux::StagingError> outcome;
};
[[nodiscard]] std::optional<TransferRecord> read_transfer(platform::DurableFiles&);
[[nodiscard]] bool write_transfer(platform::DurableFiles&, const TransferRecord&, const UpdateWindow&);
}
