#pragma once
#include <sbk_edge/platform/durable_files.hpp>
#include <sbk_edge/update/state_machine.hpp>

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace sbk::edge::update {

struct MaintenanceHoldRequest {
    std::string job_id, operation_id, release_id, target_slot;
    std::int64_t deadline_ms{}, now_ms{};
};
struct MaintenanceHandshakeOutcome {
    MaintenanceDecision decision{MaintenanceDecision::deferred_unsafe_state};
    // Runtime đã xác nhận đang giữ trạng thái bảo trì; thiếu xác nhận thì không coi là granted (fail-closed).
    bool runtime_acknowledged{false};
    std::string detail;
};
// Cầu nối tới runtime. request_hold có thể chậm; service không giữ khóa đọc khi gọi.
class MaintenanceHandshakeClient {
public:
    virtual ~MaintenanceHandshakeClient() = default;
    [[nodiscard]] virtual MaintenanceHandshakeOutcome request_hold(const MaintenanceHoldRequest&) = 0;
    virtual void release_hold(std::string_view job_id, std::string_view operation_id, std::string_view reason) noexcept = 0;
};

struct JobServiceOptions {
    std::size_t max_history_jobs{16};
    std::uint64_t max_artifact_bytes{default_max_artifact_bytes};
    // update_download_progress chỉ ghi đĩa khi phần trăm tăng ít nhất ngần này kể từ lần ghi trước.
    std::uint32_t progress_persist_step_percent{25};
};

// 200 ok/replay, 201 created, 400 invalid, 404 not_found, 409 conflict/busy/cancel_forbidden/deferred,
// 500 persistence_failed, 503 maintenance_unavailable.
struct JobApiResponse {
    int status{400};
    bool accepted{false};
    bool idempotent_replay{false};
    std::string reason;
    OtaJobSnapshot snapshot;
    OtaSlotState slots;
};

enum class JobServiceOpenError { none, io, corrupt, invalid_initial_slots };
struct JobServiceOpenResult;

// Chủ sở hữu job OTA duy nhất: bọc OtaStateMachine, lưu bền qua platform::DurableFiles (persist-before-ack) và làm
// maintenance handshake với runtime. Thay đổi chạy trên bản sao, ghi nguyên tử rồi mới commit và trả thành công.
// Đọc (status/get_job/...) chỉ dùng bản view đã cache nên không bao giờ bị chặn bởi handshake hay I/O đĩa.
class OtaJobService final {
public:
    ~OtaJobService();
    OtaJobService(const OtaJobService&) = delete;
    OtaJobService& operator=(const OtaJobService&) = delete;

    // Thiếu file: khởi tạo từ initial_slots và ghi nguyên tử. File hỏng/bị sửa: lỗi `corrupt`, không xóa hay ghi đè file cũ.
    [[nodiscard]] static JobServiceOpenResult open(std::unique_ptr<platform::DurableFiles> store, OtaSlotState initial_slots,
        MaintenanceHandshakeClient* maintenance, JobServiceOptions options = {});

    [[nodiscard]] JobApiResponse submit_job(const OtaJobOffer&, std::int64_t now_ms);
    [[nodiscard]] JobApiResponse begin_download(std::string_view job_id, std::int64_t now_ms);
    [[nodiscard]] JobApiResponse update_download_progress(std::string_view job_id, std::uint64_t bytes_received, std::int64_t now_ms);
    [[nodiscard]] JobApiResponse complete_download_and_verify(std::string_view job_id, std::string_view verified_sha256,
        std::uint64_t verified_bytes, bool signature_valid, std::int64_t now_ms);
    [[nodiscard]] JobApiResponse fail_download(std::string_view job_id, std::string_view error_code, std::string_view detail, std::int64_t now_ms);
    [[nodiscard]] JobApiResponse record_preflight(std::string_view job_id, const PreflightVerdict&, std::int64_t now_ms);
    [[nodiscard]] JobApiResponse trigger_maintenance(std::string_view job_id, std::int64_t deadline_ms, std::int64_t now_ms);
    [[nodiscard]] JobApiResponse record_install_result(std::string_view job_id, bool success, std::string_view error_code,
        std::string_view detail, std::int64_t now_ms);
    [[nodiscard]] JobApiResponse enter_boot_trial(std::string_view job_id, std::string_view booted_slot,
        std::string_view booted_version, std::int64_t now_ms);
    [[nodiscard]] JobApiResponse evaluate_trial_health(std::string_view job_id, const TrialHealthGateInput&, std::int64_t now_ms);
    [[nodiscard]] JobApiResponse mark_reported(std::string_view job_id, std::int64_t now_ms);
    [[nodiscard]] JobApiResponse cancel_job(std::string_view job_id, std::string_view reason, std::int64_t now_ms);
    [[nodiscard]] JobApiResponse reset_to_idle();

    // Truy vấn không chặn: chỉ đọc view đã cache.
    [[nodiscard]] JobApiResponse get_job(std::string_view job_id) const;
    [[nodiscard]] OtaJobSnapshot current_job() const;
    [[nodiscard]] OtaSlotState current_slots() const;
    // Job đã kết thúc, mới nhất trước (gồm job hiện tại nếu đã terminal), tối đa max_history_jobs.
    [[nodiscard]] std::vector<OtaJobSnapshot> recent_jobs() const;
    // JSON công khai: không secret, không đường dẫn đĩa.
    [[nodiscard]] std::string format_status_json() const;

private:
    struct Impl;
    explicit OtaJobService(std::unique_ptr<Impl>);
    std::unique_ptr<Impl> impl_;
};

struct JobServiceOpenResult {
    std::unique_ptr<OtaJobService> service;
    JobServiceOpenError error{JobServiceOpenError::none};
    std::string detail;
    [[nodiscard]] bool ok() const noexcept { return service != nullptr; }
};
}
