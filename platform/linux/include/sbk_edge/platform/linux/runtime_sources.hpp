#pragma once
#include <sbk_edge/platform/linux/release_files.hpp>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace sbk::edge::platform::linux {
struct KernelMemory {
    std::uint64_t total_kib{};
    std::optional<std::uint64_t> available_kib;
};
[[nodiscard]] std::optional<KernelMemory> parse_kernel_memory(std::string_view) noexcept;
struct LinuxSystemFacts {
    update::Identity boot{};
    std::uint64_t time_namespace_device{}, time_namespace_inode{}, mount_namespace_device{}, mount_namespace_inode{};
    std::uint64_t pid_namespace_device{}, pid_namespace_inode{};
    std::string kernel_release, kernel_machine, abi, libc;
    std::uint16_t elf_machine{};
    ExecutableFileIdentity executable;
    KernelMemory memory;
};
class ObservedLinuxSystem;
struct LinuxSystemResult {
    ReleaseFilesError error{ReleaseFilesError::none};
    std::shared_ptr<const ObservedLinuxSystem> system;
};
[[nodiscard]] LinuxSystemResult capture_linux_system(const update::UpdateWindow&) noexcept;
// Actual self/kernel observations only, no boot/layout/verity/board capability.
// One serial owner; clock source outlives the view. check does not renew freshness.
class ObservedLinuxSystem final {
public:
    ~ObservedLinuxSystem();
    ObservedLinuxSystem(const ObservedLinuxSystem&) = delete;
    ObservedLinuxSystem& operator=(const ObservedLinuxSystem&) = delete;
    [[nodiscard]] const LinuxSystemFacts& facts() const noexcept;
    [[nodiscard]] std::int64_t valid_until_ms() const noexcept;
    [[nodiscard]] ReleaseFilesError check(const update::UpdateWindow&) const noexcept;
private:
    friend LinuxSystemResult capture_linux_system(const update::UpdateWindow&) noexcept;
    struct Impl;
    explicit ObservedLinuxSystem(std::unique_ptr<Impl>);
    std::unique_ptr<Impl> impl_;
};
struct StartupFileBinding {
    std::string component, path;
    update::Digest expected{}; // Applied receipt, never a replacement hash from the file.
};
class ProtectedStartupFiles;
struct StartupFilesResult {
    ReleaseFilesError error{ReleaseFilesError::none};
    std::shared_ptr<const ProtectedStartupFiles> files;
};
// Bootstrap root/UID and trusted owner receipt bindings. This proves raw file
// equality, not producer authentication, schema validity or actual running PIDs.
[[nodiscard]] StartupFilesResult capture_startup_files(const std::filesystem::path& root, std::uint32_t authority_uid,
    std::span<const StartupFileBinding>, const update::UpdateWindow&) noexcept;
class ProtectedStartupFiles final {
public:
    ~ProtectedStartupFiles();
    ProtectedStartupFiles(const ProtectedStartupFiles&) = delete;
    ProtectedStartupFiles& operator=(const ProtectedStartupFiles&) = delete;
    [[nodiscard]] std::span<const StartupFileBinding> bindings() const noexcept;
    [[nodiscard]] std::int64_t valid_until_ms() const noexcept;
    [[nodiscard]] ReleaseFilesError check(const update::UpdateWindow&) const noexcept;
private:
    friend StartupFilesResult capture_startup_files(const std::filesystem::path&, std::uint32_t,
        std::span<const StartupFileBinding>, const update::UpdateWindow&) noexcept;
    struct Impl;
    explicit ProtectedStartupFiles(std::unique_ptr<Impl>);
    std::unique_ptr<Impl> impl_;
};
class ProtectedPublication;
struct PublicationResult {
    ReleaseFilesError error{ReleaseFilesError::none};
    std::shared_ptr<const ProtectedPublication> publication;
};
[[nodiscard]] PublicationResult read_protected_publication(const ProtectedFileLocation&, const update::UpdateWindow&) noexcept;
// Immutable read-time copy (<=16KiB). Atomic publisher replacement is allowed;
// check preserves root/clock provenance, not the current filename. The caller
// must recapture and compare semantic CAS before using it for a changing source.
class ProtectedPublication final {
public:
    ~ProtectedPublication();
    ProtectedPublication(const ProtectedPublication&) = delete;
    ProtectedPublication& operator=(const ProtectedPublication&) = delete;
    [[nodiscard]] std::string_view bytes() const noexcept;
    [[nodiscard]] std::int64_t valid_until_ms() const noexcept;
    [[nodiscard]] ReleaseFilesError check(const update::UpdateWindow&) const noexcept;
private:
    friend PublicationResult read_protected_publication(const ProtectedFileLocation&, const update::UpdateWindow&) noexcept;
    struct Impl;
    explicit ProtectedPublication(std::unique_ptr<Impl>);
    std::unique_ptr<Impl> impl_;
};
class PinnedConfiguration;
struct PinnedConfigurationResult {
    ReleaseFilesError error{ReleaseFilesError::none};
    std::shared_ptr<const PinnedConfiguration> configuration;
};
[[nodiscard]] PinnedConfigurationResult read_pinned_configuration(const ProtectedFileLocation&, const update::UpdateWindow&) noexcept;
// Immutable startup configuration, NOT a fresh observation or authorization.
// Every use checks the original file/root/mount namespace under its current
// operation window. Any replacement/change fences it until process restart.
class PinnedConfiguration final {
public:
    ~PinnedConfiguration();
    PinnedConfiguration(const PinnedConfiguration&) = delete;
    PinnedConfiguration& operator=(const PinnedConfiguration&) = delete;
    [[nodiscard]] std::string_view bytes() const noexcept;
    [[nodiscard]] FileNodeId node() const noexcept;
    [[nodiscard]] ReleaseFilesError check(const update::UpdateWindow&) const noexcept;
private:
    friend PinnedConfigurationResult read_pinned_configuration(const ProtectedFileLocation&, const update::UpdateWindow&) noexcept;
    struct Impl;
    explicit PinnedConfiguration(std::unique_ptr<Impl>);
    std::unique_ptr<Impl> impl_;
};
struct ProcessBirth {
    std::uint32_t pid{};
    std::uint64_t start_ticks{};
    bool operator==(const ProcessBirth&) const = default;
};
[[nodiscard]] std::optional<ProcessBirth> parse_process_birth(std::string_view) noexcept;
class LiveProcessSet;
struct ProcessSetResult {
    ReleaseFilesError error{ReleaseFilesError::none};
    std::shared_ptr<const LiveProcessSet> processes;
};
[[nodiscard]] ProcessSetResult pin_live_processes(std::span<const ProcessBirth>, const update::UpdateWindow&) noexcept;
// Kernel liveness/birth only, no executable or producer authentication. The
// assembler must bind expected births to its protected publisher and boot/ns.
class LiveProcessSet final {
public:
    ~LiveProcessSet();
    LiveProcessSet(const LiveProcessSet&) = delete;
    LiveProcessSet& operator=(const LiveProcessSet&) = delete;
    [[nodiscard]] std::span<const ProcessBirth> births() const noexcept;
    [[nodiscard]] std::int64_t valid_until_ms() const noexcept;
    [[nodiscard]] ReleaseFilesError check(const update::UpdateWindow&) const noexcept;
private:
    friend ProcessSetResult pin_live_processes(std::span<const ProcessBirth>, const update::UpdateWindow&) noexcept;
    struct Impl;
    explicit LiveProcessSet(std::unique_ptr<Impl>);
    std::unique_ptr<Impl> impl_;
};
}  // namespace sbk::edge::platform::linux
