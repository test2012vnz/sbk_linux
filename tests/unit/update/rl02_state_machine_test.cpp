// RL02: nghiệm thu OtaStateMachine (mục 13.5/13.6) và tích hợp với FileTrialBackend + ConfirmationOwner thật.
#include <sbk_edge/update/state_machine.hpp>
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <openssl/evp.h>

#include <atomic>
#include <array>
#include <thread>
#include <utility>
#include <vector>

#ifdef SBK_EDGE_HAS_FILE_BACKEND
#include <sbk_edge/update/confirmation_owner.hpp>
#include <sbk_edge/update/development/file_backend.hpp>
#include "support/durable_test_support.hpp"
#endif

namespace sbk::edge::update {
namespace {
using nlohmann::json;

OtaSlotState slots() { return {"slot_a", "slot_b", "slot_a", "1.0.0", "1.0.0"}; }
OtaJobOffer offer(const std::string& id = "job-1", JobSource source = JobSource::web, const std::string& version = "1.1.0") {
    OtaJobOffer o;
    o.job_id = id; o.idempotency_key = "key-" + id; o.source = source; o.release_id = "rel-" + id;
    o.target_version = version; o.artifact_sha256 = std::string(64, 'a'); o.artifact_bytes = 1000; o.max_boot_attempts = 3;
    return o;
}
PreflightVerdict all_ok() { return {true, true, true, true, true, true, "ok"}; }
TrialHealthGateInput healthy() {
    TrialHealthGateInput in;
    in.data_writable = in.hardware_resolved = in.config_schema_valid = in.services_ipc_ready = in.runtime_heartbeat_ok = true;
    in.required_bus_ok = in.binding_matches_job = in.stable_window_elapsed = true;
    return in;
}
std::string sha_hex(const std::string& bytes) {
    std::array<unsigned char, EVP_MAX_MD_SIZE> d{}; unsigned n = 0;
    EXPECT_EQ(EVP_Digest(bytes.data(), bytes.size(), d.data(), &n, EVP_sha256(), nullptr), 1);
    static constexpr char hex[] = "0123456789abcdef"; std::string out;
    for (unsigned i = 0; i < n; ++i) { out.push_back(hex[d[i] >> 4]); out.push_back(hex[d[i] & 15]); }
    return out;
}
std::string resign(json body) {
    body.erase("state_sha256"); body["state_sha256"] = sha_hex(body.dump()); return body.dump();
}
// Đưa job đã được offer tới stage mong muốn bằng đúng API công khai.
void advance(OtaStateMachine& sm, const OtaJobOffer& o, JobStage target, std::int64_t& t) {
    for (int guard = 0; guard < 20 && sm.snapshot().stage != target; ++guard) {
        TransitionResult r;
        switch (sm.snapshot().stage) {
        case JobStage::offered: r = sm.begin_download(o.job_id, ++t); break;
        case JobStage::downloading:
            ASSERT_TRUE(sm.update_download_progress(o.job_id, o.artifact_bytes / 2, ++t).accepted);
            r = sm.complete_download_and_verify(o.job_id, o.artifact_sha256, o.artifact_bytes, true, ++t); break;
        case JobStage::verified: r = sm.record_preflight(o.job_id, all_ok(), ++t); break;
        case JobStage::preflight_passed: r = sm.request_maintenance(o.job_id, ++t); break;
        case JobStage::waiting_maintenance:
            r = sm.record_maintenance_result(o.job_id, target == JobStage::deferred ? MaintenanceDecision::deferred_unsafe_state
                : MaintenanceDecision::granted, "gate", ++t); break;
        case JobStage::installing: r = sm.record_install_result(o.job_id, true, "", "", ++t); break;
        case JobStage::pending_reboot: r = sm.enter_boot_trial(o.job_id, "slot_b", o.target_version, ++t); break;
        default: FAIL() << "cannot advance from " << to_string(sm.snapshot().stage);
        }
        ASSERT_TRUE(r.accepted) << r.reason;
    }
    ASSERT_EQ(sm.snapshot().stage, target);
}
OtaStateMachine started(const OtaJobOffer& o, JobStage target, std::int64_t& t) {
    OtaStateMachine sm(slots());
    EXPECT_TRUE(sm.offer_job(o, ++t).accepted);
    advance(sm, o, target, t);
    return sm;
}
void expect_untouched_slots(const OtaStateMachine& sm) {
    const auto s = sm.slot_state();
    EXPECT_EQ(s.active_slot, "slot_a"); EXPECT_EQ(s.last_good_slot, "slot_a"); EXPECT_EQ(s.inactive_slot, "slot_b");
    EXPECT_EQ(s.current_version, "1.0.0"); EXPECT_EQ(s.last_good_version, "1.0.0");
}

TEST(Rl02Lifecycle, HappyPathFullLifecycleAndSlotSwap) {
    std::int64_t t = 100;
    OtaStateMachine sm(slots());
    const auto o = offer();
    EXPECT_EQ(sm.snapshot().stage, JobStage::idle);
    auto r = sm.offer_job(o, ++t);
    ASSERT_TRUE(r.accepted); EXPECT_FALSE(r.idempotent_replay);
    EXPECT_EQ(r.snapshot.stage, JobStage::offered); EXPECT_EQ(r.snapshot.target_slot, "slot_b"); EXPECT_EQ(r.snapshot.progress_percent, 0U);
    ASSERT_TRUE((r = sm.begin_download(o.job_id, ++t)).accepted); EXPECT_EQ(r.snapshot.stage, JobStage::downloading);
    ASSERT_TRUE((r = sm.update_download_progress(o.job_id, 250, ++t)).accepted); EXPECT_EQ(r.snapshot.progress_percent, 25U);
    ASSERT_TRUE((r = sm.complete_download_and_verify(o.job_id, o.artifact_sha256, o.artifact_bytes, true, ++t)).accepted);
    EXPECT_EQ(r.snapshot.stage, JobStage::verified); EXPECT_EQ(r.snapshot.progress_percent, 100U);
    ASSERT_TRUE((r = sm.record_preflight(o.job_id, all_ok(), ++t)).accepted); EXPECT_EQ(r.snapshot.stage, JobStage::preflight_passed);
    ASSERT_TRUE((r = sm.request_maintenance(o.job_id, ++t)).accepted); EXPECT_EQ(r.snapshot.stage, JobStage::waiting_maintenance);
    ASSERT_TRUE((r = sm.record_maintenance_result(o.job_id, MaintenanceDecision::granted, "", ++t)).accepted);
    EXPECT_EQ(r.snapshot.stage, JobStage::installing);
    ASSERT_TRUE((r = sm.record_install_result(o.job_id, true, "", "", ++t)).accepted);
    EXPECT_EQ(r.snapshot.stage, JobStage::pending_reboot); EXPECT_EQ(r.snapshot.active_slot, "slot_a");
    EXPECT_EQ(r.snapshot.last_good_slot, "slot_a");

    // Biên giới reboot: xuất, hủy đối tượng, nạp lại.
    const auto saved = sm.export_state_json();
    std::string error;
    auto restored = OtaStateMachine::restore_from_state_json(saved, &error);
    ASSERT_TRUE(restored) << error;
    EXPECT_EQ(restored->export_state_json(), saved);
    auto& after = *restored;
    ASSERT_TRUE((r = after.enter_boot_trial(o.job_id, "slot_b", "1.1.0", ++t)).accepted);
    EXPECT_EQ(r.snapshot.stage, JobStage::boot_trial); EXPECT_EQ(r.snapshot.boot_attempts_used, 1U);
    EXPECT_EQ(r.snapshot.active_slot, "slot_b"); EXPECT_EQ(r.snapshot.last_good_slot, "slot_a");
    ASSERT_TRUE((r = after.evaluate_trial_health(o.job_id, healthy(), ++t)).accepted);
    EXPECT_EQ(r.snapshot.stage, JobStage::confirmed); EXPECT_EQ(r.snapshot.active_slot, "slot_b"); EXPECT_EQ(r.snapshot.last_good_slot, "slot_b");
    const auto s = after.slot_state();
    EXPECT_EQ(s.inactive_slot, "slot_a"); EXPECT_EQ(s.current_version, "1.1.0"); EXPECT_EQ(s.last_good_version, "1.1.0");
    ASSERT_TRUE((r = after.mark_reported(o.job_id, ++t)).accepted); EXPECT_EQ(r.snapshot.stage, JobStage::reported);
    ASSERT_TRUE(after.reset_to_idle().accepted);
    EXPECT_EQ(after.snapshot().stage, JobStage::idle); EXPECT_EQ(after.slot_state(), s);
    // Job kế tiếp cài vào slot cũ (A/B ping-pong).
    r = after.offer_job(offer("job-2", JobSource::mqtt, "1.2.0"), ++t);
    ASSERT_TRUE(r.accepted); EXPECT_EQ(r.snapshot.target_slot, "slot_a");
    EXPECT_GT(r.snapshot.revision, 10U);
}

TEST(Rl02Offer, OfferValidationRejectsHostileFieldsAndBadSlotState) {
    OtaStateMachine sm(slots());
    std::int64_t t = 0;
    auto bad = [&](auto mutate, const char* reason) {
        auto o = offer(); mutate(o);
        const auto r = sm.offer_job(o, ++t);
        EXPECT_FALSE(r.accepted); EXPECT_EQ(r.reason, reason); EXPECT_EQ(r.snapshot.stage, JobStage::idle);
    };
    bad([](OtaJobOffer& o) { o.job_id = "../dev/sda"; }, "invalid_offer_job_id");
    bad([](OtaJobOffer& o) { o.job_id = "/dev/mmcblk0p2"; }, "invalid_offer_job_id");
    bad([](OtaJobOffer& o) { o.job_id.clear(); }, "invalid_offer_job_id");
    bad([](OtaJobOffer& o) { o.job_id = "a\nb"; }, "invalid_offer_job_id");
    bad([](OtaJobOffer& o) { o.idempotency_key = std::string(129, 'k'); }, "invalid_offer_idempotency_key");
    bad([](OtaJobOffer& o) { o.release_id = "rel id"; }, "invalid_offer_release_id");
    bad([](OtaJobOffer& o) { o.target_version = "1.0/../x"; }, "invalid_offer_target_version");
    bad([](OtaJobOffer& o) { o.artifact_sha256 = std::string(64, 'A'); }, "invalid_offer_artifact_sha256");
    bad([](OtaJobOffer& o) { o.artifact_sha256 = std::string(63, 'a'); }, "invalid_offer_artifact_sha256");
    bad([](OtaJobOffer& o) { o.artifact_bytes = 0; }, "invalid_offer_artifact_bytes");
    bad([](OtaJobOffer& o) { o.artifact_bytes = default_max_artifact_bytes + 1; }, "invalid_offer_artifact_bytes");
    bad([](OtaJobOffer& o) { o.max_boot_attempts = 0; }, "invalid_offer_max_boot_attempts");
    bad([](OtaJobOffer& o) { o.max_boot_attempts = 6; }, "invalid_offer_max_boot_attempts");
    EXPECT_EQ(sm.snapshot().revision, 0U);

    auto s = slots(); s.inactive_slot = s.active_slot; EXPECT_THROW(OtaStateMachine{s}, std::invalid_argument);
    s = slots(); s.active_slot = "Slot A"; EXPECT_THROW(OtaStateMachine{s}, std::invalid_argument);
    s = slots(); s.inactive_slot.clear(); EXPECT_THROW(OtaStateMachine{s}, std::invalid_argument);
    s = slots(); s.last_good_slot = "slot_c"; EXPECT_THROW(OtaStateMachine{s}, std::invalid_argument);
    s = slots(); s.last_good_slot = "slot_b"; EXPECT_THROW(OtaStateMachine{s}, std::invalid_argument);
    EXPECT_THROW(OtaStateMachine(slots(), 0), std::invalid_argument);
}

TEST(Rl02Offer, IdempotencyAndSingleInstallOwner) {
    std::int64_t t = 0;
    OtaStateMachine sm(slots());
    // Web, MQTT và cloud đều qua cùng một state machine.
    int index = 0;
    for (const auto source : {JobSource::web, JobSource::mqtt, JobSource::cloud}) {
        const auto o = offer("job-" + std::to_string(++index), source);
        const auto r = sm.offer_job(o, ++t);
        ASSERT_TRUE(r.accepted) << r.reason; EXPECT_EQ(r.snapshot.source, source); EXPECT_EQ(r.snapshot.stage, JobStage::offered);
        // Job thứ hai khi job này còn active bị chặn.
        const auto busy = sm.offer_job(offer("other", JobSource::cloud), ++t);
        EXPECT_FALSE(busy.accepted); EXPECT_EQ(busy.reason, "busy_other_job_active"); EXPECT_EQ(busy.snapshot.job_id, o.job_id);
        // Replay đúng payload: không đổi trạng thái.
        const auto revision = sm.snapshot().revision;
        const auto replay = sm.offer_job(o, ++t);
        EXPECT_TRUE(replay.accepted); EXPECT_TRUE(replay.idempotent_replay); EXPECT_EQ(sm.snapshot().revision, revision);
        // Cùng key khác payload.
        auto conflicting = o; conflicting.artifact_sha256 = std::string(64, 'b');
        EXPECT_EQ(sm.offer_job(conflicting, ++t).reason, "idempotency_conflict");
        conflicting = o; conflicting.artifact_bytes += 1;
        EXPECT_EQ(sm.offer_job(conflicting, ++t).reason, "idempotency_conflict");
        conflicting = o; conflicting.release_id = "rel-other";
        EXPECT_EQ(sm.offer_job(conflicting, ++t).reason, "idempotency_conflict");
        conflicting = o; conflicting.job_id = "job-other";
        EXPECT_EQ(sm.offer_job(conflicting, ++t).reason, "idempotency_conflict");
        EXPECT_EQ(sm.snapshot().revision, revision);
        ASSERT_TRUE(sm.cancel_job(o.job_id, "test", ++t).accepted);
        // Vẫn replay khi job đã ở terminal stage, kể cả sau reset (chống replay sau reboot).
        EXPECT_TRUE(sm.offer_job(o, ++t).idempotent_replay); EXPECT_EQ(sm.snapshot().stage, JobStage::cancelled);
        ASSERT_TRUE(sm.reset_to_idle().accepted);
        const auto after_reset = sm.offer_job(o, ++t);
        EXPECT_TRUE(after_reset.accepted); EXPECT_TRUE(after_reset.idempotent_replay);
        EXPECT_EQ(after_reset.snapshot.stage, JobStage::cancelled); EXPECT_EQ(sm.snapshot().stage, JobStage::idle);
        conflicting = o; conflicting.artifact_bytes = 5;
        EXPECT_EQ(sm.offer_job(conflicting, ++t).reason, "idempotency_conflict");
    }
    // Replay sau khi export/restore.
    const auto last = offer("job-3", JobSource::cloud);
    auto restored = OtaStateMachine::restore_from_state_json(sm.export_state_json());
    ASSERT_TRUE(restored);
    EXPECT_TRUE(restored->offer_job(last, ++t).idempotent_replay);
    EXPECT_EQ(restored->snapshot().stage, JobStage::idle);
}

TEST(Rl02Maintenance, DeferredRetryAndSafeCancelBoundary) {
    std::int64_t t = 0;
    const auto o = offer();
    {
        auto sm = started(o, JobStage::waiting_maintenance, t);
        for (const auto decision : {MaintenanceDecision::deferred_unsafe_state, MaintenanceDecision::deferred_outside_window, MaintenanceDecision::timed_out}) {
            auto r = sm.record_maintenance_result(o.job_id, decision, "gate\nclosed", ++t);
            ASSERT_TRUE(r.accepted); EXPECT_EQ(r.snapshot.stage, JobStage::deferred);
            EXPECT_EQ(r.snapshot.error_detail, "gate?closed");
            // deferred không nhảy thẳng sang installing và không nhận cấp quyền khi chưa xin lại.
            EXPECT_FALSE(sm.record_maintenance_result(o.job_id, MaintenanceDecision::granted, "", ++t).accepted);
            EXPECT_FALSE(sm.record_install_result(o.job_id, true, "", "", ++t).accepted);
            ASSERT_TRUE((r = sm.request_maintenance(o.job_id, ++t)).accepted); EXPECT_EQ(r.snapshot.stage, JobStage::waiting_maintenance);
            EXPECT_TRUE(r.snapshot.error_code.empty());
        }
        ASSERT_TRUE(sm.record_maintenance_result(o.job_id, MaintenanceDecision::granted, "", ++t).accepted);
        EXPECT_EQ(sm.snapshot().stage, JobStage::installing);
        expect_untouched_slots(sm);
    }
    for (const auto stage : {JobStage::offered, JobStage::downloading, JobStage::verified, JobStage::preflight_passed,
             JobStage::waiting_maintenance, JobStage::deferred}) {
        auto sm = started(o, stage, t);
        EXPECT_TRUE(is_cancelable_stage(stage)) << to_string(stage);
        const auto r = sm.cancel_job(o.job_id, "operator requested", ++t);
        EXPECT_TRUE(r.accepted) << to_string(stage) << r.reason;
        EXPECT_EQ(r.snapshot.stage, JobStage::cancelled); EXPECT_EQ(r.snapshot.error_code, "cancelled");
        expect_untouched_slots(sm);
        EXPECT_FALSE(sm.cancel_job(o.job_id, "again", ++t).accepted);
    }
    for (const auto stage : {JobStage::installing, JobStage::pending_reboot, JobStage::boot_trial, JobStage::confirmed, JobStage::rollback}) {
        EXPECT_FALSE(is_cancelable_stage(stage));
        auto sm = started(o, JobStage::boot_trial, t);
        if (stage == JobStage::confirmed) { ASSERT_TRUE(sm.evaluate_trial_health(o.job_id, healthy(), ++t).accepted); }
        if (stage == JobStage::rollback) {
            auto in = healthy(); in.required_capability_missing = true;
            ASSERT_TRUE(sm.evaluate_trial_health(o.job_id, in, ++t).accepted);
        }
        if (stage == JobStage::installing || stage == JobStage::pending_reboot) {
            sm = started(o, stage, t);
        }
        ASSERT_EQ(sm.snapshot().stage, stage);
        const auto before = sm.export_state_json();
        const auto r = sm.cancel_job(o.job_id, "late", ++t);
        EXPECT_FALSE(r.accepted); EXPECT_EQ(r.reason, "cancel_forbidden_after_install_start") << to_string(stage);
        EXPECT_EQ(sm.export_state_json(), before);
    }
    OtaStateMachine sm(slots());
    EXPECT_EQ(sm.cancel_job("none", "x", 1).reason, "no_active_job");
    ASSERT_TRUE(sm.offer_job(o, 1).accepted);
    EXPECT_EQ(sm.cancel_job("wrong", "x", 2).reason, "job_id_mismatch");
}

TEST(Rl02Failures, DownloadVerifyPreflightInstallFailuresNeverSwitchSlot) {
    std::int64_t t = 0;
    const auto o = offer();
    auto expect_failed = [&](OtaStateMachine& sm, const TransitionResult& r, const std::string& code) {
        ASSERT_TRUE(r.accepted) << r.reason;
        EXPECT_EQ(r.snapshot.stage, JobStage::failed); EXPECT_EQ(r.snapshot.error_code, code);
        expect_untouched_slots(sm);
        // Thiết bị trở lại dùng được: reset rồi nhận job mới.
        ASSERT_TRUE(sm.reset_to_idle().accepted);
        ASSERT_TRUE(sm.offer_job(offer("retry", JobSource::cloud), ++t).accepted);
    };
    {
        auto sm = started(o, JobStage::downloading, t);
        expect_failed(sm, sm.complete_download_and_verify(o.job_id, std::string(64, 'b'), o.artifact_bytes, true, ++t), "verification_failed");
    }
    {
        auto sm = started(o, JobStage::downloading, t);
        expect_failed(sm, sm.complete_download_and_verify(o.job_id, o.artifact_sha256, o.artifact_bytes, false, ++t), "verification_failed");
    }
    {
        auto sm = started(o, JobStage::downloading, t);
        expect_failed(sm, sm.complete_download_and_verify(o.job_id, o.artifact_sha256, o.artifact_bytes - 1, true, ++t), "verification_failed");
    }
    {
        auto sm = started(o, JobStage::downloading, t);
        expect_failed(sm, sm.fail_download(o.job_id, "network_lost", "reset by peer", ++t), "network_lost");
    }
    {
        auto sm = started(o, JobStage::downloading, t);
        expect_failed(sm, sm.fail_download(o.job_id, "Bad Code!", "x", ++t), "download_failed");
    }
    using Flag = bool PreflightVerdict::*;
    const std::array<std::pair<Flag, const char*>, 6> flags{{
        {&PreflightVerdict::board_compatible, "preflight_board_incompatible"}, {&PreflightVerdict::storage_ok, "preflight_storage_not_ok"},
        {&PreflightVerdict::bootloader_ready, "preflight_bootloader_not_ready"}, {&PreflightVerdict::schema_compatible, "preflight_schema_incompatible"},
        {&PreflightVerdict::credential_ok, "preflight_credential_not_ok"}, {&PreflightVerdict::version_allowed, "preflight_version_not_allowed"}}};
    for (const auto& [flag, code] : flags) {
        auto sm = started(o, JobStage::verified, t);
        auto verdict = all_ok(); verdict.*flag = false;
        expect_failed(sm, sm.record_preflight(o.job_id, verdict, ++t), code);
    }
    {
        auto sm = started(o, JobStage::installing, t);
        expect_failed(sm, sm.record_install_result(o.job_id, false, "flash_write_failed", "slot b write", ++t), "flash_write_failed");
    }
    {
        auto sm = started(o, JobStage::installing, t);
        expect_failed(sm, sm.record_install_result(o.job_id, false, "", "", ++t), "install_failed");
    }
    // Sai thứ tự/sai job_id: từ chối và không đổi gì.
    auto sm = started(o, JobStage::offered, t);
    const auto before = sm.export_state_json();
    const std::vector<TransitionResult> denied{
        sm.update_download_progress(o.job_id, 1, ++t), sm.complete_download_and_verify(o.job_id, o.artifact_sha256, o.artifact_bytes, true, ++t),
        sm.record_preflight(o.job_id, all_ok(), ++t), sm.request_maintenance(o.job_id, ++t),
        sm.record_maintenance_result(o.job_id, MaintenanceDecision::granted, "", ++t), sm.record_install_result(o.job_id, true, "", "", ++t),
        sm.enter_boot_trial(o.job_id, "slot_b", "1.1.0", ++t), sm.evaluate_trial_health(o.job_id, healthy(), ++t),
        sm.mark_reported(o.job_id, ++t), sm.begin_download("other", ++t), sm.reset_to_idle()};
    for (const auto& r : denied) { EXPECT_FALSE(r.accepted) << r.reason; }
    EXPECT_EQ(sm.export_state_json(), before);
    ASSERT_TRUE(sm.begin_download(o.job_id, ++t).accepted);
    EXPECT_FALSE(sm.begin_download(o.job_id, ++t).accepted);
    EXPECT_EQ(sm.update_download_progress(o.job_id, 400, ++t).reason, "ok");
    EXPECT_EQ(sm.update_download_progress(o.job_id, 399, ++t).reason, "progress_not_monotonic");
    EXPECT_EQ(sm.update_download_progress(o.job_id, o.artifact_bytes + 1, ++t).reason, "progress_exceeds_artifact_bytes");
}

TEST(Rl02BootTrial, HealthGateOfflineToleranceAndRollback) {
    std::int64_t t = 0;
    const auto o = offer();
    {   // Thiết bị hiện trường và WAN/VPN offline không làm hỏng image.
        auto sm = started(o, JobStage::boot_trial, t);
        auto in = healthy(); in.field_devices_offline = true; in.wan_or_vpn_offline = true;
        const auto r = sm.evaluate_trial_health(o.job_id, in, ++t);
        ASSERT_TRUE(r.accepted); EXPECT_EQ(r.snapshot.stage, JobStage::confirmed);
        EXPECT_EQ(sm.slot_state().last_good_slot, "slot_b");
    }
    {   // Chưa đủ cửa sổ ổn định hoặc một điều kiện local chưa đạt (chưa quá deadline): tiếp tục chờ.
        auto sm = started(o, JobStage::boot_trial, t);
        auto in = healthy(); in.stable_window_elapsed = false;
        auto r = sm.evaluate_trial_health(o.job_id, in, ++t);
        EXPECT_TRUE(r.accepted); EXPECT_EQ(r.reason, "waiting_health"); EXPECT_EQ(r.snapshot.stage, JobStage::boot_trial);
        for (bool TrialHealthGateInput::*flag : {&TrialHealthGateInput::data_writable, &TrialHealthGateInput::hardware_resolved,
                 &TrialHealthGateInput::config_schema_valid, &TrialHealthGateInput::services_ipc_ready,
                 &TrialHealthGateInput::runtime_heartbeat_ok, &TrialHealthGateInput::required_bus_ok}) {
            in = healthy(); in.*flag = false;
            r = sm.evaluate_trial_health(o.job_id, in, ++t);
            EXPECT_EQ(r.snapshot.stage, JobStage::boot_trial); EXPECT_EQ(r.reason, "waiting_health");
            // Quá deadline với điều kiện local hỏng: rollback.
            in.health_deadline_exceeded = true;
            auto other = started(o, JobStage::boot_trial, t);
            r = other.evaluate_trial_health(o.job_id, in, ++t);
            EXPECT_EQ(r.snapshot.stage, JobStage::rollback); EXPECT_EQ(r.snapshot.error_code, "health_deadline_exceeded");
        }
    }
    {   // Thiếu capability bắt buộc: rollback, giữ last_good.
        auto sm = started(o, JobStage::boot_trial, t);
        auto in = healthy(); in.required_capability_missing = true;
        const auto r = sm.evaluate_trial_health(o.job_id, in, ++t);
        ASSERT_TRUE(r.accepted); EXPECT_EQ(r.snapshot.stage, JobStage::rollback); EXPECT_EQ(r.snapshot.error_code, "required_capability_missing");
        expect_untouched_slots(sm);
        EXPECT_EQ(r.snapshot.active_slot, "slot_a");
        ASSERT_TRUE(sm.mark_reported(o.job_id, ++t).accepted);
    }
    {   // Hết số lần boot thử.
        auto sm = started(o, JobStage::boot_trial, t);
        EXPECT_EQ(sm.snapshot().boot_attempts_used, 1U);
        for (unsigned attempt = 2; attempt <= 3; ++attempt) {
            const auto r = sm.enter_boot_trial(o.job_id, "slot_b", "1.1.0", ++t);
            ASSERT_TRUE(r.accepted); EXPECT_EQ(r.snapshot.stage, JobStage::boot_trial); EXPECT_EQ(r.snapshot.boot_attempts_used, attempt);
        }
        const auto r = sm.enter_boot_trial(o.job_id, "slot_b", "1.1.0", ++t);
        ASSERT_TRUE(r.accepted); EXPECT_EQ(r.snapshot.stage, JobStage::rollback); EXPECT_EQ(r.snapshot.error_code, "boot_attempts_exhausted");
        expect_untouched_slots(sm);
    }
    {   // Bootloader tự fallback về last_good ngay lần boot đầu.
        auto sm = started(o, JobStage::pending_reboot, t);
        const auto r = sm.enter_boot_trial(o.job_id, "slot_a", "1.0.0", ++t);
        ASSERT_TRUE(r.accepted); EXPECT_EQ(r.snapshot.stage, JobStage::rollback); EXPECT_EQ(r.snapshot.error_code, "bootloader_fallback_to_last_good");
        expect_untouched_slots(sm);
    }
    {   // Fallback sau một lần thử đã vào trial.
        auto sm = started(o, JobStage::boot_trial, t);
        const auto r = sm.enter_boot_trial(o.job_id, "slot_a", "1.0.0", ++t);
        ASSERT_TRUE(r.accepted); EXPECT_EQ(r.snapshot.stage, JobStage::rollback);
        expect_untouched_slots(sm);
    }
    {   // Binding sai: không xác nhận nhầm job cũ.
        auto sm = started(o, JobStage::boot_trial, t);
        auto in = healthy(); in.binding_matches_job = false;
        const auto r = sm.evaluate_trial_health(o.job_id, in, ++t);
        EXPECT_FALSE(r.accepted); EXPECT_EQ(r.reason, "trial_binding_mismatch"); EXPECT_EQ(r.snapshot.stage, JobStage::boot_trial);
        EXPECT_EQ(sm.slot_state().last_good_slot, "slot_a");
        EXPECT_FALSE(sm.evaluate_trial_health("old-job", healthy(), ++t).accepted);
    }
    {   // Boot vào slot/phiên bản lạ bị từ chối fail-closed.
        auto sm = started(o, JobStage::pending_reboot, t);
        EXPECT_EQ(sm.enter_boot_trial(o.job_id, "slot_c", "1.1.0", ++t).reason, "unexpected_boot_slot");
        EXPECT_EQ(sm.enter_boot_trial(o.job_id, "slot_b", "9.9.9", ++t).reason, "unexpected_boot_version");
        EXPECT_EQ(sm.enter_boot_trial(o.job_id, "/dev/sda", "1.1.0", ++t).reason, "invalid_boot_report");
        EXPECT_EQ(sm.snapshot().stage, JobStage::pending_reboot); EXPECT_EQ(sm.snapshot().boot_attempts_used, 0U);
    }
    {   // Rollback rồi báo cáo xong, job mới vẫn cài vào slot_b.
        auto sm = started(o, JobStage::boot_trial, t);
        auto in = healthy(); in.required_capability_missing = true;
        ASSERT_TRUE(sm.evaluate_trial_health(o.job_id, in, ++t).accepted);
        ASSERT_TRUE(sm.mark_reported(o.job_id, ++t).accepted); ASSERT_TRUE(sm.reset_to_idle().accepted);
        EXPECT_EQ(sm.offer_job(offer("job-next"), ++t).snapshot.target_slot, "slot_b");
    }
}

TEST(Rl02Persistence, RoundTripAndTamperRejection) {
    std::int64_t t = 0;
    const auto o = offer();
    for (const auto stage : {JobStage::offered, JobStage::downloading, JobStage::verified, JobStage::preflight_passed,
             JobStage::waiting_maintenance, JobStage::deferred, JobStage::installing, JobStage::pending_reboot, JobStage::boot_trial}) {
        auto sm = started(o, stage, t);
        const auto saved = sm.export_state_json();
        std::string error;
        auto restored = OtaStateMachine::restore_from_state_json(saved, &error);
        ASSERT_TRUE(restored) << to_string(stage) << ' ' << error;
        EXPECT_EQ(restored->export_state_json(), saved);
        const auto a = sm.snapshot(), b = restored->snapshot();
        EXPECT_EQ(a.stage, b.stage); EXPECT_EQ(a.revision, b.revision); EXPECT_EQ(a.target_slot, b.target_slot);
        EXPECT_EQ(a.boot_attempts_used, b.boot_attempts_used); EXPECT_EQ(sm.slot_state(), restored->slot_state());
    }
    auto sm = started(o, JobStage::pending_reboot, t);
    const auto saved = sm.export_state_json();
    // JSON không chứa secret hay đường dẫn thiết bị.
    EXPECT_EQ(saved.find("/dev"), std::string::npos); EXPECT_EQ(saved.find("password"), std::string::npos);
    // Mọi thay đổi một byte đều bị từ chối.
    for (std::size_t i = 0; i < saved.size(); ++i) {
        auto mutated = saved; mutated[i] = mutated[i] == 'X' ? 'Y' : 'X';
        std::string error;
        EXPECT_FALSE(OtaStateMachine::restore_from_state_json(mutated, &error)) << "byte " << i;
        EXPECT_FALSE(error.empty());
    }
    // Mọi bản cắt cụt đều bị từ chối.
    for (std::size_t n = 0; n < saved.size(); ++n) {
        EXPECT_FALSE(OtaStateMachine::restore_from_state_json(std::string_view(saved).substr(0, n))) << "prefix " << n;
    }
    std::string error;
    EXPECT_FALSE(OtaStateMachine::restore_from_state_json(saved + "x", &error));
    EXPECT_FALSE(OtaStateMachine::restore_from_state_json(std::string(70 * 1024, ' '), &error)); EXPECT_EQ(error, "state_json_size_invalid");
    EXPECT_FALSE(OtaStateMachine::restore_from_state_json("", &error));
    {
        auto doc = json::parse(saved); doc["job"]["error_code"] = "tampered";
        EXPECT_FALSE(OtaStateMachine::restore_from_state_json(doc.dump(), &error)); EXPECT_EQ(error, "state_sha256_mismatch");
    }
    // Ký lại sau khi sửa: vẫn phải bị chặn bởi schema và bất biến.
    const auto good = json::parse(saved);
    ASSERT_TRUE(OtaStateMachine::restore_from_state_json(resign(good)));
    auto expect_rejected = [&](auto mutate, const char* code) {
        auto doc = good; mutate(doc);
        std::string why;
        EXPECT_FALSE(OtaStateMachine::restore_from_state_json(resign(doc), &why)) << code;
        EXPECT_EQ(why, code);
    };
    expect_rejected([](json& d) { d["schema_version"] = 2; }, "schema_version_unsupported");
    expect_rejected([](json& d) { d["extra"] = 1; }, "state_json_malformed");
    expect_rejected([](json& d) { d["job"]["stage"] = "warp"; }, "state_invalid");
    expect_rejected([](json& d) { d["job"]["stage"] = "idle"; }, "state_invalid");
    expect_rejected([](json& d) { d["job"]["stage"] = "boot_trial"; }, "state_invalid");  // slot chưa hoán đổi
    expect_rejected([](json& d) { d["slot_state"]["inactive_slot"] = d["slot_state"]["active_slot"]; }, "state_invalid");
    expect_rejected([](json& d) { d["slot_state"]["active_slot"] = "../x"; }, "state_invalid");
    expect_rejected([](json& d) { d["job"]["target_slot"] = "slot_a"; }, "state_invalid");
    expect_rejected([](json& d) { d["job"]["artifact_sha256"] = "zz"; }, "state_invalid");
    expect_rejected([](json& d) { d["job"]["bytes_received"] = 1001; }, "state_invalid");
    expect_rejected([](json& d) { d["job"]["boot_attempts_used"] = 9; }, "state_invalid");
    expect_rejected([](json& d) { d["job"]["artifact_bytes"] = "1000"; }, "state_json_malformed");
    expect_rejected([](json& d) { d["revision"] = -1; }, "state_json_malformed");
    expect_rejected([](json& d) { d["job"].erase("source"); }, "state_json_malformed");
    expect_rejected([](json& d) { d["last_completed"] = {{"idempotency_key", "k"}, {"job_id", "j"}, {"release_id", "r"},
        {"artifact_sha256", std::string(64, 'a')}, {"artifact_bytes", 1}, {"stage", "installing"}}; }, "state_invalid");
    // Không có job nhưng active != last_good.
    expect_rejected([](json& d) { d.erase("job"); d["slot_state"]["last_good_slot"] = "slot_b"; }, "state_invalid");
}

#ifdef SBK_EDGE_HAS_FILE_BACKEND
namespace integration {
using namespace sbk::edge::update::development;
class Clock final : public UpdateClock {
public:
    ClockPair value{1000, 1100};
    std::optional<ClockPair> now() const noexcept override { return value; }
    void advance(std::int64_t n) { value.monotonic_ms += n; value.boottime_ms += n; }
};
class Ids final : public UpdateOperationIds {
public:
    std::optional<Identity> next(const UpdateWindow&) override { return Identity{10}; }
};
class Rig {
public:
    Rig() {
        a = LabAdmission{{{1}, {2}, {3}, {4}, {5}, {6}, 1, "rootfs.1"}, {}, {1000, 1100}, ServiceContext{{7}, {8}, {9}}};
        current = LabPlatformContext{a.binding.boot, {a.binding.hardware, a.binding.config, a.binding.data}};
        backend = std::make_unique<FileTrialBackend>(file_test::files(backend_root.path), a, [this] { return current; });
        EXPECT_TRUE(backend->open(window(), true));
        journal = std::make_unique<TrialJournal>(file_test::files(journal_root.path));
        owner = std::make_unique<ConfirmationOwner>(*journal, *backend, clock, ids);
        EXPECT_EQ(owner->enroll(true).phase, ConfirmationPhase::waiting_health);
    }
    UpdateWindow window() { return {clock, clock.value, clock.value.monotonic_ms + 500, 5, {}}; }
    ConfirmationReport observe_healthy() {
        ConfirmationReport report;
        for (unsigned seq = 1; seq <= 6; ++seq) {
            report = owner->observe({a.binding, {20}, {21}, seq, clock.value.monotonic_ms, true, true, true, true, true});
            clock.advance(1000);
        }
        return report;
    }
    // Chuyển kết quả của owner thật thành đầu vào health gate cho state machine.
    TrialHealthGateInput gate(bool confirmed) {
        auto in = healthy();
        in.binding_matches_job = backend->inspect(window()).binding == a.binding;
        in.stable_window_elapsed = confirmed;
        return in;
    }
    file_test::TempRoot backend_root, journal_root;
    Clock clock;
    Ids ids;
    LabAdmission a;
    std::optional<LabPlatformContext> current;
    std::unique_ptr<FileTrialBackend> backend;
    std::unique_ptr<TrialJournal> journal;
    std::unique_ptr<ConfirmationOwner> owner;
};
TEST(Rl02Integration, FileTrialBackendAndConfirmationOwnerConfirmAndRollback) {
    std::int64_t t = 0;
    const auto o = offer();
    {   // (a) health đạt: owner xác nhận receipt trên backend, state machine -> confirmed -> reported.
        Rig rig;
        auto sm = started(o, JobStage::boot_trial, t);
        const auto report = rig.observe_healthy();
        ASSERT_EQ(report.phase, ConfirmationPhase::confirmed);
        ASSERT_EQ(rig.backend->inspect(rig.window()).phase, BackendPhase::confirmed);
        EXPECT_EQ(sm.snapshot().stage, JobStage::boot_trial);
        const auto r = sm.evaluate_trial_health(o.job_id, rig.gate(report.phase == ConfirmationPhase::confirmed), ++t);
        ASSERT_TRUE(r.accepted); EXPECT_EQ(r.snapshot.stage, JobStage::confirmed);
        EXPECT_EQ(sm.slot_state().last_good_slot, "slot_b");
        ASSERT_TRUE(sm.mark_reported(o.job_id, ++t).accepted); EXPECT_EQ(sm.snapshot().stage, JobStage::reported);
    }
    {   // (b) health hỏng: owner yêu cầu rollback, backend hoàn tất rollback, state machine -> rollback -> reported.
        Rig rig;
        auto sm = started(o, JobStage::boot_trial, t);
        ASSERT_EQ(rig.owner->observe({rig.a.binding, {20}, {21}, 1, rig.clock.value.monotonic_ms, true, true, true, true, true}).phase,
            ConfirmationPhase::waiting_health);
        rig.clock.advance(1000);
        const auto requested = rig.owner->request_rollback();
        EXPECT_EQ(requested.phase, ConfirmationPhase::rollback_requested);
        ASSERT_EQ(rig.backend->inspect(rig.window()).phase, BackendPhase::rollback_pending);
        // Chưa boot lại thì backend chưa được phép coi là rolled_back.
        EXPECT_EQ(rig.backend->complete_rollback(rig.window()), BackendAction::rejected);
        ++rig.current->boot[0]; rig.current->active = *rig.a.fallback;
        ASSERT_EQ(rig.backend->complete_rollback(rig.window()), BackendAction::accepted);
        ASSERT_EQ(rig.backend->inspect(rig.window()).phase, BackendPhase::rolled_back);
        auto in = rig.gate(false); in.health_deadline_exceeded = true;
        const auto r = sm.evaluate_trial_health(o.job_id, in, ++t);
        ASSERT_TRUE(r.accepted); EXPECT_EQ(r.snapshot.stage, JobStage::rollback);
        expect_untouched_slots(sm);
        ASSERT_TRUE(sm.mark_reported(o.job_id, ++t).accepted); EXPECT_EQ(sm.snapshot().stage, JobStage::reported);
    }
}
}
#endif

TEST(Rl02Concurrency, SnapshotExportAndTransitionsTSan) {
    OtaStateMachine sm(slots());
    std::atomic<bool> stop{false};
    std::atomic<unsigned> bad{0}, reads{0};
    std::vector<std::thread> readers;
    for (int i = 0; i < 3; ++i) {
        readers.emplace_back([&, i] {
            std::uint64_t last = 0;
            while (!stop.load()) {
                const auto snap = sm.snapshot();
                if (snap.revision < last) { ++bad; }
                last = snap.revision;
                if ((i & 1) == 0) {
                    const auto json_text = sm.export_state_json();
                    if (!OtaStateMachine::restore_from_state_json(json_text)) { ++bad; }
                } else {
                    const auto slot = sm.slot_state();
                    if (slot.active_slot == slot.inactive_slot) { ++bad; }
                }
                ++reads;
            }
        });
    }
    std::int64_t t = 0;
    const int cycles = 40;
    for (int n = 0; n < cycles; ++n) {
        const auto o = offer("job-" + std::to_string(n), n % 3 == 0 ? JobSource::web : n % 3 == 1 ? JobSource::mqtt : JobSource::cloud, "1.1.0");
        auto o2 = o;  // cài vào slot đang inactive (ping-pong)
        const auto before = sm.slot_state();
        EXPECT_TRUE(sm.offer_job(o2, ++t).accepted);
        advance(sm, o2, JobStage::pending_reboot, t);
        const auto target = sm.snapshot().target_slot;
        EXPECT_EQ(target, before.inactive_slot);
        EXPECT_TRUE(sm.enter_boot_trial(o2.job_id, target, "1.1.0", ++t).accepted);
        EXPECT_TRUE(sm.evaluate_trial_health(o2.job_id, healthy(), ++t).accepted);
        EXPECT_TRUE(sm.mark_reported(o2.job_id, ++t).accepted);
        EXPECT_TRUE(sm.reset_to_idle().accepted);
        EXPECT_EQ(sm.slot_state().active_slot, target);
    }
    stop = true;
    for (auto& th : readers) { th.join(); }
    EXPECT_EQ(bad.load(), 0U);
    EXPECT_GT(reads.load(), 0U);
    EXPECT_EQ(sm.snapshot().stage, JobStage::idle);
}
}
}
