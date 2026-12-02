#pragma once
#include <sbk_edge/update/backend.hpp>
#include <sbk_edge/update/development/service_health.hpp>
#include <sbk_edge/platform/durable_files.hpp>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

namespace sbk::edge::update::development {
inline constexpr std::uint32_t file_backend_storage_format_version = 1;
inline constexpr std::int64_t file_backend_inspection_max_ms = 500;
struct LabAdmission {
    TrialBinding binding;
    TrialPolicy policy;
    ClockPair begin;
    std::optional<ServiceContext> fallback;
    bool operator==(const LabAdmission&) const = default;
};
struct LabPlatformContext { Identity boot{}; ServiceContext active; };
struct FileBackendStorageObservation {
    std::uint32_t format_version{}, revision{};
    Digest record_sha256{}, admission_sha256{};
    BackendPhase phase{BackendPhase::unavailable};
    ClockPair sampled;
    std::int64_t valid_until_ms{};
};
using LabContextSource = std::function<std::optional<LabPlatformContext>()>;
[[nodiscard]] std::string encode_lab_admission(const LabAdmission&);
[[nodiscard]] LabAdmission decode_lab_admission(std::string_view);
// A FILE MARKER MODEL ONLY. This is not a bootloader/RAUC adapter or a source
// of production admission authority. Caller is a trusted isolated lab fixture.
class FileTrialBackend final : public UpdateBackend {
public:
    FileTrialBackend(std::unique_ptr<platform::DurableFiles>, LabAdmission, LabContextSource);
    ~FileTrialBackend();
    FileTrialBackend(const FileTrialBackend&) = delete;
    FileTrialBackend& operator=(const FileTrialBackend&) = delete;
    // Provisioning is explicit and only for an empty root in the admitted boot.
    [[nodiscard]] bool open(const UpdateWindow&, bool provision_empty = false);
    [[nodiscard]] BackendObservation inspect(const UpdateWindow&) override;
    // Same serial owner; actual ready ledger, no open/cleanup/sync/provision.
    // Admission SHA binds the immutable canonical content already in the ledger;
    // the control-file owner must separately re-read its raw admission bytes.
    [[nodiscard]] std::optional<FileBackendStorageObservation> inspect_storage(const UpdateWindow&);
    [[nodiscard]] BackendAction confirm(const TrialBinding&, const Identity&, const UpdateWindow&) override;
    [[nodiscard]] BackendAction request_rollback(const TrialBinding&, const Identity&, const UpdateWindow&) override;
    // Explicit lab receipt verification, never a reboot action.
    [[nodiscard]] BackendAction complete_rollback(const UpdateWindow&);
private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};
}
