#pragma once
// RL07 / Đường 1 · Mục 2B: điểm nối duy nhất giữa OtaJobService (đã gắn MaintenanceHandshakeClient, ví dụ
// SeqpacketMaintenanceClient) và ConfirmationOwner. Fail-closed: job chỉ sang `confirmed` khi ConfirmationOwner đã
// đạt ConfirmationPhase::confirmed (receipt thật từ UpdateBackend). Lớp này không mở socket hay file.

#include <sbk_edge/update/confirmation_owner.hpp>
#include <sbk_edge/update/job_service.hpp>

#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

namespace sbk::edge::update {

struct CoordinatorActionResult {
    JobApiResponse job_response;
    std::optional<ConfirmationReport> confirmation;  // có giá trị khi thao tác có gọi ConfirmationOwner
    bool backend_confirmed{false};
    bool backend_rolled_back{false};
    // Mô tả ngắn, không chứa path/secret: confirmed_with_receipt, waiting_health, waiting_backend_receipt,
    // confirmation_owner_unavailable, confirmation_not_applied, confirmation_needs_reconcile, confirmation_cancelled,
    // confirmation_idle, rollback_recorded, rollback_pending_backend_receipt, not_in_boot_trial, job_not_found.
    std::string coordinator_detail;
};

struct CoordinatorSnapshot {
    OtaJobSnapshot current_job;
    OtaSlotState slots;
    std::optional<ConfirmationPhase> confirmation_phase;
    std::optional<ConfirmationReason> confirmation_reason;
};

// Serial owner điều phối; các thao tác ghi được tuần tự hóa bằng một mutex nội bộ. job_service và confirmation_owner
// phải sống lâu hơn coordinator.
class OtaUpdateCoordinator final {
public:
    explicit OtaUpdateCoordinator(OtaJobService& job_service, ConfirmationOwner* confirmation_owner = nullptr);
    OtaUpdateCoordinator(const OtaUpdateCoordinator&) = delete;
    OtaUpdateCoordinator& operator=(const OtaUpdateCoordinator&) = delete;

    void set_confirmation_owner(ConfirmationOwner* confirmation_owner);

    [[nodiscard]] JobApiResponse submit_job(const OtaJobOffer& offer, std::int64_t now_ms);
    [[nodiscard]] JobApiResponse begin_download(std::string_view job_id, std::int64_t now_ms);
    [[nodiscard]] JobApiResponse update_download_progress(std::string_view job_id, std::uint64_t bytes_received, std::int64_t now_ms);
    [[nodiscard]] JobApiResponse complete_download_and_verify(std::string_view job_id, std::string_view verified_sha256,
        std::uint64_t verified_bytes, bool signature_valid, std::int64_t now_ms);
    [[nodiscard]] JobApiResponse fail_download(std::string_view job_id, std::string_view error_code, std::string_view detail,
        std::int64_t now_ms);
    [[nodiscard]] JobApiResponse record_preflight(std::string_view job_id, const PreflightVerdict& verdict, std::int64_t now_ms);
    [[nodiscard]] JobApiResponse trigger_maintenance(std::string_view job_id, std::int64_t deadline_ms, std::int64_t now_ms);
    [[nodiscard]] JobApiResponse record_install_result(std::string_view job_id, bool success, std::string_view error_code,
        std::string_view detail, std::int64_t now_ms);
    [[nodiscard]] JobApiResponse enter_boot_trial(std::string_view job_id, std::string_view booted_slot,
        std::string_view booted_version, std::int64_t now_ms);
    [[nodiscard]] JobApiResponse mark_reported(std::string_view job_id, std::int64_t now_ms);
    [[nodiscard]] JobApiResponse cancel_job(std::string_view job_id, std::string_view reason, std::int64_t now_ms);
    [[nodiscard]] JobApiResponse reset_to_idle();

    // Đồng bộ pha boot trial: xem bảng ánh xạ ConfirmationPhase trong docs/development/rl07-ota-job-service.md.
    [[nodiscard]] CoordinatorActionResult reconcile_boot_trial(std::string_view job_id, const TrialHealthProof* proof,
        const TrialHealthGateInput& gate_input, std::int64_t now_ms);
    // Chỉ ghi rollback vào job khi backend đã có receipt rolled_back; rollback_requested vẫn giữ boot_trial.
    [[nodiscard]] CoordinatorActionResult request_trial_rollback(std::string_view job_id, std::int64_t now_ms);

    [[nodiscard]] CoordinatorSnapshot snapshot() const;
    [[nodiscard]] std::string format_status_json() const;

private:
    [[nodiscard]] CoordinatorActionResult reject(int status, std::string_view reason, std::string_view detail) const;
    [[nodiscard]] CoordinatorActionResult map_report(std::string_view job_id, const ConfirmationReport& report,
        const TrialHealthGateInput& gate_input, std::int64_t now_ms, bool allow_rollback_request);
    [[nodiscard]] std::optional<CoordinatorActionResult> precheck(std::string_view job_id) const;

    OtaJobService& jobs_;
    ConfirmationOwner* owner_;
    mutable std::mutex mutex_;
};

}  // namespace sbk::edge::update
