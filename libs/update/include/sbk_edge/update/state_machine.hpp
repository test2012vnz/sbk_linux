#pragma once
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace sbk::edge::update {
// Mục 13.5 của kế hoạch: Idle -> Offered -> Downloading -> Verified -> Preflight passed -> Waiting maintenance
// -> Installing -> Pending reboot -> Boot trial -> Confirmed / Rollback -> Reported, cộng deferred/cancelled/failed.
enum class JobStage {
    idle, offered, downloading, verified, preflight_passed, waiting_maintenance, deferred, installing,
    pending_reboot, boot_trial, confirmed, rollback, reported, cancelled, failed
};
// Web, MQTT và cloud đều tạo cùng một OtaJobOffer và đi qua cùng một OtaStateMachine.
enum class JobSource { web, mqtt, cloud };

[[nodiscard]] const char* to_string(JobStage) noexcept;
[[nodiscard]] const char* to_string(JobSource) noexcept;
[[nodiscard]] constexpr bool is_terminal_stage(JobStage stage) noexcept {
    return stage == JobStage::reported || stage == JobStage::cancelled || stage == JobStage::failed;
}
// Chỉ các stage chưa chạm slot không hoạt động mới được hủy.
[[nodiscard]] constexpr bool is_cancelable_stage(JobStage stage) noexcept {
    switch (stage) {
    case JobStage::offered: case JobStage::downloading: case JobStage::verified:
    case JobStage::preflight_passed: case JobStage::waiting_maintenance: case JobStage::deferred: return true;
    default: return false;
    }
}

inline constexpr std::uint64_t default_max_artifact_bytes = 4ULL << 30;

struct OtaSlotState {
    std::string active_slot, inactive_slot, last_good_slot, current_version, last_good_version;
    bool operator==(const OtaSlotState&) const = default;
};
struct OtaJobOffer {
    std::string job_id, idempotency_key;
    JobSource source{JobSource::web};
    std::string release_id, target_version, artifact_sha256;
    std::uint64_t artifact_bytes{};
    std::uint32_t max_boot_attempts{3};
};
// Bản sao bất biến trả ra ngoài; không chứa secret hay đường dẫn thiết bị.
struct OtaJobSnapshot {
    JobStage stage{JobStage::idle};
    std::string job_id, idempotency_key;
    JobSource source{JobSource::web};
    std::string release_id, target_version, artifact_sha256;
    std::uint64_t artifact_bytes{};
    std::string target_slot, active_slot, last_good_slot;
    std::uint32_t progress_percent{}, boot_attempts_used{}, max_boot_attempts{};
    std::string error_code, error_detail;
    std::uint64_t revision{};
    std::int64_t stage_entered_at_ms{};
};
struct TransitionResult {
    bool accepted{};
    bool idempotent_replay{};
    std::string reason;
    OtaJobSnapshot snapshot;
};
struct PreflightVerdict {
    bool board_compatible{}, storage_ok{}, bootloader_ready{}, schema_compatible{}, credential_ok{}, version_allowed{};
    std::string detail;
};
enum class MaintenanceDecision { granted, deferred_unsafe_state, deferred_outside_window, timed_out };
// Mục 13.6. Thiết bị hiện trường và WAN/VPN offline chỉ được ghi nhận, không làm hỏng image.
struct TrialHealthGateInput {
    bool data_writable{}, hardware_resolved{}, config_schema_valid{}, services_ipc_ready{},
        runtime_heartbeat_ok{}, required_bus_ok{}, binding_matches_job{}, stable_window_elapsed{};
    bool field_devices_offline{}, wan_or_vpn_offline{};
    bool health_deadline_exceeded{}, required_capability_missing{};
};

// Chủ sở hữu cài đặt duy nhất: một job chưa kết thúc tại một thời điểm. Mọi chuyển trạng thái sai thứ tự bị từ chối
// (fail-closed) và không đổi trạng thái. Thời điểm là steady/monotonic mili giây do caller cấp. Lớp này không có I/O;
// ghi slot, bootloader và xác nhận boot thật thuộc adapter bên dưới.
class OtaStateMachine final {
public:
    // Ném std::invalid_argument nếu OtaSlotState hoặc max_artifact_bytes không hợp lệ.
    explicit OtaStateMachine(OtaSlotState slots, std::uint64_t max_artifact_bytes = default_max_artifact_bytes);
    ~OtaStateMachine();
    OtaStateMachine(OtaStateMachine&&) noexcept;
    OtaStateMachine& operator=(OtaStateMachine&&) noexcept;
    OtaStateMachine(const OtaStateMachine&) = delete;
    OtaStateMachine& operator=(const OtaStateMachine&) = delete;

    [[nodiscard]] TransitionResult offer_job(const OtaJobOffer&, std::int64_t now_ms);
    [[nodiscard]] TransitionResult begin_download(std::string_view job_id, std::int64_t now_ms);
    [[nodiscard]] TransitionResult update_download_progress(std::string_view job_id, std::uint64_t bytes_received, std::int64_t now_ms);
    [[nodiscard]] TransitionResult complete_download_and_verify(std::string_view job_id, std::string_view verified_sha256,
        std::uint64_t verified_bytes, bool signature_valid, std::int64_t now_ms);
    [[nodiscard]] TransitionResult fail_download(std::string_view job_id, std::string_view error_code, std::string_view detail, std::int64_t now_ms);
    [[nodiscard]] TransitionResult record_preflight(std::string_view job_id, const PreflightVerdict&, std::int64_t now_ms);
    [[nodiscard]] TransitionResult request_maintenance(std::string_view job_id, std::int64_t now_ms);
    [[nodiscard]] TransitionResult record_maintenance_result(std::string_view job_id, MaintenanceDecision, std::string_view detail, std::int64_t now_ms);
    [[nodiscard]] TransitionResult record_install_result(std::string_view job_id, bool success, std::string_view error_code,
        std::string_view detail, std::int64_t now_ms);
    [[nodiscard]] TransitionResult enter_boot_trial(std::string_view job_id, std::string_view booted_slot,
        std::string_view booted_version, std::int64_t now_ms);
    [[nodiscard]] TransitionResult evaluate_trial_health(std::string_view job_id, const TrialHealthGateInput&, std::int64_t now_ms);
    [[nodiscard]] TransitionResult mark_reported(std::string_view job_id, std::int64_t now_ms);
    [[nodiscard]] TransitionResult cancel_job(std::string_view job_id, std::string_view reason, std::int64_t now_ms);
    // Chỉ từ idle hoặc terminal stage; giữ OtaSlotState và khóa idempotency của job vừa xong để chống replay.
    [[nodiscard]] TransitionResult reset_to_idle();

    [[nodiscard]] OtaJobSnapshot snapshot() const;
    [[nodiscard]] OtaSlotState slot_state() const;
    // JSON schema_version 1 kèm state_sha256 (SHA-256 của nội dung chuẩn hóa không có trường này).
    [[nodiscard]] std::string export_state_json() const;
    // Từ chối (nullopt) nếu JSON bị sửa, cắt cụt, sai schema hoặc vi phạm bất biến slot/stage.
    [[nodiscard]] static std::optional<OtaStateMachine> restore_from_state_json(std::string_view json,
        std::string* error_out = nullptr, std::uint64_t max_artifact_bytes = default_max_artifact_bytes);

private:
    struct Impl;
    explicit OtaStateMachine(std::unique_ptr<Impl>);
    std::unique_ptr<Impl> impl_;
};
}
