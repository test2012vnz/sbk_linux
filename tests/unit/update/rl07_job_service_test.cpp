// RL07: nghiệm thu OtaJobService (persist-before-ack, maintenance handshake, truy vấn bền qua reboot, đồng thời).
#include <sbk_edge/update/job_service.hpp>
#include "support/durable_test_support.hpp"

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace sbk::edge::update {
namespace {
using nlohmann::json;
namespace plat = sbk::edge::platform;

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
std::string key_of(const OtaJobSnapshot& s) {
    return std::string(to_string(s.stage)) + "|" + s.job_id + "|" + s.target_version + "|" + s.target_slot + "|" +
        s.active_slot + "|" + s.last_good_slot + "|" + std::to_string(s.boot_attempts_used) + "|" +
        std::to_string(s.revision) + "|" + s.error_code + "|" + s.error_detail + "|" + std::to_string(s.progress_percent);
}
std::string key_of(const OtaSlotState& s) {
    return s.active_slot + "|" + s.inactive_slot + "|" + s.last_good_slot + "|" + s.current_version + "|" + s.last_good_version;
}

struct Faults {
    std::atomic<int> write_new{-1}, replace{-1}, sync{-1};
    std::atomic<int> write_calls{0}, replace_calls{0}, sync_calls{0};
};
class FaultFiles final : public plat::DurableFiles {
public:
    FaultFiles(std::unique_ptr<plat::DurableFiles> inner, std::shared_ptr<Faults> f) : inner_(std::move(inner)), f_(std::move(f)) {}
    plat::FileResult check_root() override { return inner_->check_root(); }
    plat::FileResult create_directory(std::string_view p) override { return inner_->create_directory(p); }
    plat::FileResult write_new(std::string_view p, std::string_view b) override {
        ++f_->write_calls;
        if (const int e = f_->write_new.load(); e >= 0) { return {static_cast<plat::FileError>(e)}; }
        return inner_->write_new(p, b);
    }
    plat::FileBytes read(std::string_view p, std::size_t m) override { return inner_->read(p, m); }
    plat::FileResult sync_directory(std::string_view p) override {
        ++f_->sync_calls;
        if (const int e = f_->sync.load(); e >= 0) { return {static_cast<plat::FileError>(e)}; }
        return inner_->sync_directory(p);
    }
    plat::FileResult publish_directory(std::string_view a, std::string_view b) override { return inner_->publish_directory(a, b); }
    plat::FileResult replace_file(std::string_view a, std::string_view b) override {
        ++f_->replace_calls;
        if (const int e = f_->replace.load(); e >= 0) { return {static_cast<plat::FileError>(e)}; }
        return inner_->replace_file(a, b);
    }
    plat::FileResult remove_file(std::string_view p) override { return inner_->remove_file(p); }
    plat::FileResult remove_directory(std::string_view p) override { return inner_->remove_directory(p); }
    plat::FileEntries list(std::string_view p, std::size_t m) override { return inner_->list(p, m); }
    plat::FileSpace space() override { return inner_->space(); }
private:
    std::unique_ptr<plat::DurableFiles> inner_;
    std::shared_ptr<Faults> f_;
};

class MockMaintenance final : public MaintenanceHandshakeClient {
public:
    MaintenanceHandshakeOutcome request_hold(const MaintenanceHoldRequest& req) override {
        MaintenanceHandshakeOutcome out{MaintenanceDecision::granted, true, "granted"};
        {
            std::scoped_lock lock(m);
            requests.push_back(req);
            if (!script.empty()) { out = script.front(); script.pop_front(); }
        }
        ++hold_calls;
        in_hold = true;
        if (const int d = delay_ms.load(); d > 0) { std::this_thread::sleep_for(std::chrono::milliseconds(d)); }
        if (on_hold) { on_hold(); }
        in_hold = false;
        return out;
    }
    void release_hold(std::string_view job_id, std::string_view, std::string_view reason) noexcept override {
        std::scoped_lock lock(m);
        releases.emplace_back(std::string(job_id), std::string(reason));
        ++release_calls;
    }
    std::mutex m;
    std::deque<MaintenanceHandshakeOutcome> script;
    std::vector<MaintenanceHoldRequest> requests;
    std::vector<std::pair<std::string, std::string>> releases;
    std::atomic<int> hold_calls{0}, release_calls{0}, delay_ms{0};
    std::atomic<bool> in_hold{false};
    std::function<void()> on_hold;
};

class Rl07 : public ::testing::Test {
protected:
    void SetUp() override { faults = std::make_shared<Faults>(); }
    void TearDown() override { svc.reset(); }
    JobServiceOpenResult open_raw(JobServiceOptions opt = {}, bool with_maintenance = true) {
        return OtaJobService::open(std::make_unique<FaultFiles>(file_test::files(root.path), faults), slots(),
            with_maintenance ? &maint : nullptr, opt);
    }
    void open(JobServiceOptions opt = {}, bool with_maintenance = true) {
        svc.reset();
        auto r = open_raw(opt, with_maintenance);
        ASSERT_TRUE(r.ok()) << r.detail;
        svc = std::move(r.service);
    }
    void reopen(JobServiceOptions opt = {}) { open(opt); }
    JobApiResponse to_preflight(const std::string& id, JobSource src = JobSource::web, const std::string& ver = "1.1.0") {
        auto r = svc->submit_job(offer(id, src, ver), tick());
        EXPECT_EQ(r.status, 201) << r.reason;
        EXPECT_EQ(svc->begin_download(id, tick()).status, 200);
        EXPECT_EQ(svc->complete_download_and_verify(id, std::string(64, 'a'), 1000, true, tick()).status, 200);
        r = svc->record_preflight(id, all_ok(), tick());
        EXPECT_EQ(r.snapshot.stage, JobStage::preflight_passed);
        return r;
    }
    void to_installing(const std::string& id) {
        to_preflight(id);
        const auto r = svc->trigger_maintenance(id, tick() + 1000, tick());
        ASSERT_EQ(r.status, 200) << r.reason;
        ASSERT_EQ(r.snapshot.stage, JobStage::installing);
    }
    void to_pending_reboot(const std::string& id) {
        to_installing(id);
        ASSERT_EQ(svc->record_install_result(id, true, "", "", tick()).snapshot.stage, JobStage::pending_reboot);
    }
    void to_boot_trial(const std::string& id) {
        to_pending_reboot(id);
        const auto cur = svc->current_job();
        const auto r = svc->enter_boot_trial(id, cur.target_slot, cur.target_version, tick());
        ASSERT_EQ(r.snapshot.stage, JobStage::boot_trial) << r.reason;
    }
    void to_confirmed(const std::string& id) {
        to_boot_trial(id);
        const auto r = svc->evaluate_trial_health(id, healthy(), tick());
        ASSERT_EQ(r.snapshot.stage, JobStage::confirmed) << r.reason;
    }
    void full_cycle(const std::string& id, const std::string& ver) {
        to_preflight(id, JobSource::cloud, ver);
        ASSERT_EQ(svc->trigger_maintenance(id, tick() + 1000, tick()).status, 200);
        ASSERT_TRUE(svc->record_install_result(id, true, "", "", tick()).accepted);
        const auto cur = svc->current_job();
        ASSERT_TRUE(svc->enter_boot_trial(id, cur.target_slot, cur.target_version, tick()).accepted);
        ASSERT_EQ(svc->evaluate_trial_health(id, healthy(), tick()).snapshot.stage, JobStage::confirmed);
        ASSERT_EQ(svc->mark_reported(id, tick()).snapshot.stage, JobStage::reported);
    }
    std::int64_t tick() { return now_ += 10; }
    std::vector<std::string> tmp_files() {
        std::vector<std::string> out;
        for (const auto& e : std::filesystem::directory_iterator(root.path)) {
            if (e.path().filename().string().starts_with("ota_job_state.json.tmp.")) { out.push_back(e.path().filename().string()); }
        }
        return out;
    }
    std::string state_bytes() { return file_test::get(root.path / "ota_job_state.json"); }

    file_test::TempRoot root;
    std::shared_ptr<Faults> faults;
    MockMaintenance maint;
    std::unique_ptr<OtaJobService> svc;
    std::int64_t now_{1000};
};

// ---------------------------------------------------------------- 1
TEST_F(Rl07, SingleOwnerIdempotencyAndInputHardening) {
    for (const auto src : {JobSource::web, JobSource::mqtt, JobSource::cloud}) {
        file_test::TempRoot fresh;
        svc.reset();
        auto r = OtaJobService::open(file_test::files(fresh.path), slots(), &maint);
        ASSERT_TRUE(r.ok()) << r.detail;
        svc = std::move(r.service);

        const auto created = svc->submit_job(offer("job-1", src), 10);
        EXPECT_EQ(created.status, 201);
        EXPECT_TRUE(created.accepted);
        EXPECT_FALSE(created.idempotent_replay);
        EXPECT_EQ(created.snapshot.source, src);
        EXPECT_EQ(created.snapshot.stage, JobStage::offered);

        const auto replay = svc->submit_job(offer("job-1", src), 20);
        EXPECT_EQ(replay.status, 200);
        EXPECT_TRUE(replay.idempotent_replay);
        EXPECT_EQ(replay.snapshot.revision, created.snapshot.revision);

        auto conflict = offer("job-1", src);
        conflict.release_id = "rel-other";
        const auto c = svc->submit_job(conflict, 30);
        EXPECT_EQ(c.status, 409);
        EXPECT_EQ(c.reason, "idempotency_conflict");

        const auto busy = svc->submit_job(offer("job-2", src), 40);
        EXPECT_EQ(busy.status, 409);
        EXPECT_EQ(busy.reason, "busy_other_job_active");
        EXPECT_EQ(svc->current_job().job_id, "job-1");
        svc.reset();
    }
    // Cùng một khóa idempotency từ nguồn khác (cloud sau web) vẫn là replay nếu payload y hệt.
    svc.reset();
    open();
    const auto first = svc->submit_job(offer("job-9", JobSource::web), 10);
    ASSERT_EQ(first.status, 201);
    const int replaces = faults->replace_calls.load();
    const auto again = svc->submit_job(offer("job-9", JobSource::web), 11);
    EXPECT_EQ(again.status, 200);
    EXPECT_EQ(faults->replace_calls.load(), replaces) << "replay must not touch the disk";
    EXPECT_EQ(svc->submit_job(offer("job-7"), 12).reason, "busy_other_job_active");
}

TEST_F(Rl07, HostileInputIsRejectedBeforeAnyStateChange) {
    open();
    const int replaces = faults->replace_calls.load();
    const std::vector<std::string> bad = {"../etc", "a..b", "/dev/sda", "x/dev/y", "a;b", "a|b", "a&b", "a$b", "a`b", "a\nb"};
    for (const auto& value : bad) {
        for (int field = 0; field < 4; ++field) {
            auto o = offer("job-h");
            (field == 0 ? o.job_id : field == 1 ? o.idempotency_key : field == 2 ? o.release_id : o.target_version) = value;
            const auto r = svc->submit_job(o, 10);
            EXPECT_EQ(r.status, 400) << value << " field " << field;
            EXPECT_FALSE(r.accepted);
        }
    }
    EXPECT_EQ(svc->current_job().stage, JobStage::idle);
    EXPECT_EQ(faults->replace_calls.load(), replaces);
    EXPECT_EQ(svc->get_job("job-h").status, 404);
    EXPECT_EQ(svc->begin_download("job-h", 1).status, 404);
    EXPECT_EQ(svc->submit_job(offer("job-ok"), 11).status, 201);
}

// ---------------------------------------------------------------- 2
TEST_F(Rl07, MaintenanceHandshakeDeferredRetryAndGranted) {
    open();
    to_preflight("job-1");

    maint.script = {{MaintenanceDecision::deferred_unsafe_state, false, "busy_sampling"}};
    auto r = svc->trigger_maintenance("job-1", 5000, tick());
    EXPECT_EQ(r.status, 409);
    EXPECT_EQ(r.reason, "maintenance_deferred");
    EXPECT_FALSE(r.accepted);
    EXPECT_EQ(r.snapshot.stage, JobStage::deferred);
    EXPECT_EQ(r.snapshot.error_code, "deferred_unsafe_state");
    EXPECT_EQ(r.snapshot.error_detail, "busy_sampling");
    ASSERT_EQ(maint.requests.size(), 1U);
    EXPECT_EQ(maint.requests[0].job_id, "job-1");
    EXPECT_EQ(maint.requests[0].release_id, "rel-job-1");
    EXPECT_EQ(maint.requests[0].target_slot, "slot_b");
    EXPECT_EQ(maint.requests[0].deadline_ms, 5000);
    EXPECT_FALSE(maint.requests[0].operation_id.empty());

    reopen();  // trạng thái deferred phải sống sót qua restart
    EXPECT_EQ(svc->current_job().stage, JobStage::deferred);

    maint.script = {{MaintenanceDecision::deferred_outside_window, false, "window_closed"}};
    r = svc->trigger_maintenance("job-1", 6000, tick());
    EXPECT_EQ(r.status, 409);
    EXPECT_EQ(r.snapshot.error_code, "deferred_outside_window");

    // granted nhưng runtime chưa ack: fail-closed.
    maint.script = {{MaintenanceDecision::granted, false, "granted_without_ack"}};
    r = svc->trigger_maintenance("job-1", 7000, tick());
    EXPECT_EQ(r.status, 409);
    EXPECT_EQ(r.snapshot.stage, JobStage::deferred);
    EXPECT_EQ(r.snapshot.error_code, "deferred_unsafe_state");
    EXPECT_EQ(r.snapshot.error_detail, "runtime_ack_missing");

    maint.script = {{MaintenanceDecision::timed_out, false, "slow"}};
    r = svc->trigger_maintenance("job-1", 8000, tick());
    EXPECT_EQ(r.status, 409);
    EXPECT_EQ(r.snapshot.error_code, "maintenance_timed_out");

    maint.script = {{MaintenanceDecision::granted, true, "granted"}};
    r = svc->trigger_maintenance("job-1", 9000, tick());
    EXPECT_EQ(r.status, 200) << r.reason;
    EXPECT_TRUE(r.accepted);
    EXPECT_EQ(r.reason, "maintenance_granted");
    EXPECT_EQ(r.snapshot.stage, JobStage::installing);
    EXPECT_EQ(maint.hold_calls.load(), 5);

    reopen();
    EXPECT_EQ(svc->current_job().stage, JobStage::installing);
    // Sai stage hoặc sai job_id không gọi runtime.
    const int holds = maint.hold_calls.load();
    EXPECT_EQ(svc->trigger_maintenance("job-1", 1, tick()).status, 409);
    EXPECT_EQ(svc->trigger_maintenance("nope", 1, tick()).status, 404);
    EXPECT_EQ(maint.hold_calls.load(), holds);
}

TEST_F(Rl07, MaintenanceClientUnavailableKeepsStage) {
    open({}, /*with_maintenance=*/false);
    to_preflight("job-1");
    const auto r = svc->trigger_maintenance("job-1", 5000, tick());
    EXPECT_EQ(r.status, 503);
    EXPECT_EQ(r.reason, "maintenance_client_unavailable");
    EXPECT_EQ(r.snapshot.stage, JobStage::preflight_passed);
    EXPECT_EQ(svc->current_job().stage, JobStage::preflight_passed);
}

// ---------------------------------------------------------------- 3
TEST_F(Rl07, CancelSafeBoundaryAndHoldRelease) {
    // Cancel được ở offered, downloading, verified, preflight_passed.
    for (int target = 0; target < 4; ++target) {
        file_test::TempRoot fresh;
        svc.reset();
        auto o = OtaJobService::open(file_test::files(fresh.path), slots(), &maint);
        ASSERT_TRUE(o.ok());
        svc = std::move(o.service);
        const std::string id = "job-c" + std::to_string(target);
        ASSERT_EQ(svc->submit_job(offer(id), tick()).status, 201);
        if (target >= 1) { ASSERT_TRUE(svc->begin_download(id, tick()).accepted); }
        if (target >= 2) { ASSERT_TRUE(svc->complete_download_and_verify(id, std::string(64, 'a'), 1000, true, tick()).accepted); }
        if (target >= 3) { ASSERT_TRUE(svc->record_preflight(id, all_ok(), tick()).accepted); }
        const int releases = maint.release_calls.load();
        const auto c = svc->cancel_job(id, "operator", tick());
        EXPECT_EQ(c.status, 200) << c.reason << " target " << target;
        EXPECT_EQ(c.snapshot.stage, JobStage::cancelled);
        EXPECT_EQ(maint.release_calls.load(), releases) << "no maintenance was requested";
        EXPECT_EQ(svc->get_job(id).snapshot.stage, JobStage::cancelled);
    }
    // deferred: đã từng yêu cầu maintenance nên phải release_hold.
    open();
    to_preflight("job-d");
    maint.script = {{MaintenanceDecision::deferred_unsafe_state, false, "x"}};
    ASSERT_EQ(svc->trigger_maintenance("job-d", 1000, tick()).snapshot.stage, JobStage::deferred);
    const auto c = svc->cancel_job("job-d", "operator", tick());
    EXPECT_EQ(c.status, 200);
    EXPECT_EQ(c.snapshot.stage, JobStage::cancelled);
    ASSERT_EQ(maint.releases.size(), 1U);
    EXPECT_EQ(maint.releases[0].first, "job-d");
    EXPECT_EQ(svc->cancel_job("job-d", "again", tick()).status, 409) << "cancelled is terminal";
    EXPECT_EQ(svc->cancel_job("nope", "x", tick()).status, 404);
}

TEST_F(Rl07, CancelForbiddenAfterInstallStart) {
    open();
    to_installing("job-1");
    auto r = svc->cancel_job("job-1", "late", tick());
    EXPECT_EQ(r.status, 409);
    EXPECT_EQ(r.reason, "cancel_forbidden_after_install_start");
    EXPECT_EQ(svc->current_job().stage, JobStage::installing);
    EXPECT_EQ(maint.release_calls.load(), 0);

    ASSERT_TRUE(svc->record_install_result("job-1", true, "", "", tick()).accepted);
    EXPECT_EQ(svc->cancel_job("job-1", "late", tick()).reason, "cancel_forbidden_after_install_start");
    const auto cur = svc->current_job();
    ASSERT_TRUE(svc->enter_boot_trial("job-1", cur.target_slot, cur.target_version, tick()).accepted);
    EXPECT_EQ(svc->cancel_job("job-1", "late", tick()).reason, "cancel_forbidden_after_install_start");
    ASSERT_EQ(svc->evaluate_trial_health("job-1", healthy(), tick()).snapshot.stage, JobStage::confirmed);
    EXPECT_EQ(svc->cancel_job("job-1", "late", tick()).reason, "cancel_forbidden_after_install_start");

    file_test::TempRoot fresh;
    svc.reset();
    auto o = OtaJobService::open(file_test::files(fresh.path), slots(), &maint);
    ASSERT_TRUE(o.ok());
    svc = std::move(o.service);
    to_boot_trial("job-r");
    auto in = healthy();
    in.required_capability_missing = true;
    ASSERT_EQ(svc->evaluate_trial_health("job-r", in, tick()).snapshot.stage, JobStage::rollback);
    EXPECT_EQ(svc->cancel_job("job-r", "late", tick()).reason, "cancel_forbidden_after_install_start");
    EXPECT_EQ(svc->current_slots().active_slot, "slot_a") << "rollback restored last good slot";
}

// ---------------------------------------------------------------- 4
TEST_F(Rl07, RebootPersistenceExactStageAndVersions) {
    open();
    auto check_survives = [&](JobStage expect_stage) {
        const auto cur_before = svc->current_job();
        const auto slots_before = svc->current_slots();
        const auto status_before = svc->format_status_json();
        const auto recent_before = svc->recent_jobs();
        ASSERT_EQ(cur_before.stage, expect_stage);
        reopen();
        EXPECT_EQ(key_of(svc->current_job()), key_of(cur_before));
        EXPECT_EQ(key_of(svc->current_slots()), key_of(slots_before));
        EXPECT_EQ(svc->format_status_json(), status_before);
        ASSERT_EQ(svc->recent_jobs().size(), recent_before.size());
        const auto got = svc->get_job("job-1");
        EXPECT_EQ(got.status, 200);
        EXPECT_EQ(key_of(got.snapshot), key_of(cur_before));
        const auto replay = svc->submit_job(offer("job-1"), tick());
        EXPECT_EQ(replay.status, 200) << replay.reason;
        EXPECT_TRUE(replay.idempotent_replay);
    };
    to_preflight("job-1");
    maint.script = {{MaintenanceDecision::deferred_unsafe_state, false, "x"}};
    ASSERT_EQ(svc->trigger_maintenance("job-1", 1000, tick()).snapshot.stage, JobStage::deferred);
    check_survives(JobStage::deferred);

    ASSERT_EQ(svc->trigger_maintenance("job-1", 2000, tick()).snapshot.stage, JobStage::installing);
    check_survives(JobStage::installing);
    ASSERT_TRUE(svc->record_install_result("job-1", true, "", "", tick()).accepted);
    check_survives(JobStage::pending_reboot);

    const auto cur = svc->current_job();
    ASSERT_TRUE(svc->enter_boot_trial("job-1", cur.target_slot, cur.target_version, tick()).accepted);
    check_survives(JobStage::boot_trial);
    {
        const auto j = json::parse(svc->format_status_json());
        EXPECT_EQ(j["current_job"]["boot_attempts_used"], 1);
        EXPECT_EQ(j["candidate_version"], "1.1.0");
        EXPECT_EQ(j["current_version"], "1.0.0");
        EXPECT_EQ(j["last_good_version"], "1.0.0");
        EXPECT_EQ(j["active_slot"], "slot_b");
    }
    ASSERT_EQ(svc->evaluate_trial_health("job-1", healthy(), tick()).snapshot.stage, JobStage::confirmed);
    check_survives(JobStage::confirmed);
    {
        const auto j = json::parse(svc->format_status_json());
        EXPECT_EQ(j["current_version"], "1.1.0");
        EXPECT_EQ(j["last_good_version"], "1.1.0");
        EXPECT_EQ(j["last_good_slot"], "slot_b");
    }
    ASSERT_EQ(svc->mark_reported("job-1", tick()).snapshot.stage, JobStage::reported);
    check_survives(JobStage::reported);
    EXPECT_EQ(svc->recent_jobs().size(), 1U);
    EXPECT_TRUE(json::parse(svc->format_status_json())["candidate_version"].get<std::string>().empty());

    // Sau reset + job mới, job cũ nằm trong lịch sử bền.
    ASSERT_TRUE(svc->reset_to_idle().accepted);
    EXPECT_EQ(svc->current_job().stage, JobStage::idle);
    ASSERT_EQ(svc->submit_job(offer("job-2", JobSource::mqtt, "1.2.0"), tick()).status, 201);
    reopen();
    EXPECT_EQ(svc->current_job().job_id, "job-2");
    ASSERT_EQ(svc->recent_jobs().size(), 1U);
    EXPECT_EQ(svc->recent_jobs()[0].job_id, "job-1");
    EXPECT_EQ(svc->get_job("job-1").snapshot.stage, JobStage::reported);
    EXPECT_EQ(svc->get_job("job-2").snapshot.stage, JobStage::offered);
    EXPECT_EQ(svc->get_job("job-3").status, 404);
    // Khóa idempotency của job đã xong vẫn chống replay.
    ASSERT_TRUE(svc->cancel_job("job-2", "x", tick()).accepted);
    ASSERT_TRUE(svc->reset_to_idle().accepted);
    EXPECT_EQ(svc->submit_job(offer("job-2", JobSource::mqtt, "1.2.0"), tick()).status, 200);
}

TEST_F(Rl07, RecentJobsAreBoundedAndNewestFirst) {
    JobServiceOptions opt;
    opt.max_history_jobs = 2;
    open(opt);
    for (int i = 1; i <= 4; ++i) { full_cycle("job-" + std::to_string(i), "1." + std::to_string(i) + ".0"); }
    auto recent = svc->recent_jobs();
    ASSERT_EQ(recent.size(), 2U);
    EXPECT_EQ(recent[0].job_id, "job-4");
    EXPECT_EQ(recent[1].job_id, "job-3");
    EXPECT_EQ(svc->get_job("job-1").status, 404) << "evicted from bounded history";
    reopen(opt);
    recent = svc->recent_jobs();
    ASSERT_EQ(recent.size(), 2U);
    EXPECT_EQ(recent[0].job_id, "job-4");
    EXPECT_EQ(svc->current_slots().current_version, "1.4.0");
}

// ---------------------------------------------------------------- 5
TEST_F(Rl07, PersistBeforeAckRollsBackOnDiskFailure) {
    open();
    const auto before_bytes = state_bytes();
    for (const auto err : {plat::FileError::no_space, plat::FileError::io, plat::FileError::locked, plat::FileError::cancelled}) {
        faults->replace = static_cast<int>(err);
        auto r = svc->submit_job(offer("job-1"), tick());
        EXPECT_EQ(r.status, 500);
        EXPECT_EQ(r.reason, "persistence_failed");
        EXPECT_FALSE(r.accepted);
        EXPECT_EQ(svc->current_job().stage, JobStage::idle);
        EXPECT_EQ(svc->get_job("job-1").status, 404);
        faults->replace = -1;
        faults->write_new = static_cast<int>(err);
        r = svc->submit_job(offer("job-1"), tick());
        EXPECT_EQ(r.status, 500);
        faults->write_new = -1;
        faults->sync = static_cast<int>(err);
        r = svc->submit_job(offer("job-1"), tick());
        EXPECT_EQ(r.status, 500);
        faults->sync = -1;
        EXPECT_TRUE(tmp_files().empty()) << "temp file must be cleaned up";
    }
    // Lần sync_directory lỗi đã thay file; ghi lại trạng thái RAM (idle) nên file vẫn mô tả idle.
    reopen();
    EXPECT_EQ(svc->current_job().stage, JobStage::idle);
    (void)before_bytes;
    // Sau khi đĩa khỏe lại, cùng offer được nhận bình thường (RAM không dính trạng thái nửa vời).
    EXPECT_EQ(svc->submit_job(offer("job-1"), tick()).status, 201);

    // Lỗi đĩa ở mọi bước sau: stage giữ nguyên và không có ack.
    faults->replace = static_cast<int>(plat::FileError::no_space);
    EXPECT_EQ(svc->begin_download("job-1", tick()).status, 500);
    EXPECT_EQ(svc->current_job().stage, JobStage::offered);
    EXPECT_EQ(svc->cancel_job("job-1", "x", tick()).status, 500);
    EXPECT_EQ(svc->current_job().stage, JobStage::offered);
    faults->replace = -1;
    EXPECT_EQ(svc->begin_download("job-1", tick()).status, 200);
    EXPECT_EQ(svc->current_job().stage, JobStage::downloading);
}

TEST_F(Rl07, GrantedThenPersistFailureReleasesHoldAndDoesNotInstall) {
    open();
    to_preflight("job-1");
    maint.on_hold = [&] { faults->replace = static_cast<int>(plat::FileError::no_space); };
    const auto r = svc->trigger_maintenance("job-1", 5000, tick());
    maint.on_hold = nullptr;
    faults->replace = -1;
    EXPECT_EQ(r.status, 500);
    EXPECT_EQ(r.reason, "persistence_failed");
    EXPECT_NE(svc->current_job().stage, JobStage::installing);
    ASSERT_EQ(maint.releases.size(), 1U);
    EXPECT_EQ(maint.releases[0].first, "job-1");
    EXPECT_EQ(maint.releases[0].second, "persistence_failed");
    // Stage bền là waiting_maintenance (hoặc deferred); chưa bao giờ installing trên đĩa.
    reopen();
    EXPECT_NE(svc->current_job().stage, JobStage::installing);
    // Có thể thử lại handshake từ trạng thái đó.
    const auto retry = svc->trigger_maintenance("job-1", 6000, tick());
    EXPECT_EQ(retry.status, 200) << retry.reason;
    EXPECT_EQ(retry.snapshot.stage, JobStage::installing);
}

TEST_F(Rl07, TamperedOrTruncatedStateFailsClosedWithoutOverwrite) {
    open();
    to_preflight("job-1");
    svc.reset();
    const std::string good = state_bytes();
    ASSERT_FALSE(good.empty());

    auto tampered = good;
    const auto pos = tampered.find("slot_a");
    ASSERT_NE(pos, std::string::npos);
    tampered[pos + 5] = 'b';  // một byte
    file_test::put(root.path / "ota_job_state.json", tampered);
    auto r = open_raw();
    EXPECT_FALSE(r.ok());
    EXPECT_EQ(r.error, JobServiceOpenError::corrupt);
    EXPECT_EQ(state_bytes(), tampered) << "corrupt file must be kept untouched";

    // Sửa số trong history/hash nhưng giữ JSON hợp lệ.
    auto bad_hash = good;
    const auto hp = bad_hash.rfind("\"sha256\":\"");
    ASSERT_NE(hp, std::string::npos);
    bad_hash[hp + 10] = bad_hash[hp + 10] == '0' ? '1' : '0';
    file_test::put(root.path / "ota_job_state.json", bad_hash);
    r = open_raw();
    EXPECT_EQ(r.error, JobServiceOpenError::corrupt);
    EXPECT_EQ(state_bytes(), bad_hash);

    file_test::put(root.path / "ota_job_state.json", good.substr(0, good.size() / 2));
    r = open_raw();
    EXPECT_EQ(r.error, JobServiceOpenError::corrupt);
    file_test::put(root.path / "ota_job_state.json", "");
    r = open_raw();
    EXPECT_EQ(r.error, JobServiceOpenError::corrupt);
    file_test::put(root.path / "ota_job_state.json", "{\"envelope_version\":2}");
    EXPECT_EQ(open_raw().error, JobServiceOpenError::corrupt);

    file_test::put(root.path / "ota_job_state.json", good);
    r = open_raw();
    ASSERT_TRUE(r.ok()) << r.detail;
    EXPECT_EQ(r.service->current_job().stage, JobStage::preflight_passed);
}

TEST_F(Rl07, MissingFileInitializesAndOrphanTempFilesAreRemoved) {
    file_test::put(root.path / "ota_job_state.json.tmp.7", "partial");
    file_test::put(root.path / "unrelated.txt", "keep");
    open();
    EXPECT_TRUE(tmp_files().empty());
    EXPECT_TRUE(std::filesystem::exists(root.path / "unrelated.txt"));
    EXPECT_TRUE(std::filesystem::exists(root.path / "ota_job_state.json"));
    EXPECT_EQ(svc->current_job().stage, JobStage::idle);
    EXPECT_EQ(key_of(svc->current_slots()), key_of(slots()));

    // Khởi tạo thất bại khi đĩa lỗi: không có service, không có file nửa vời.
    file_test::TempRoot fresh;
    faults->replace = static_cast<int>(plat::FileError::no_space);
    auto r = OtaJobService::open(std::make_unique<FaultFiles>(file_test::files(fresh.path), faults), slots(), &maint);
    EXPECT_FALSE(r.ok());
    EXPECT_EQ(r.error, JobServiceOpenError::io);
    EXPECT_FALSE(std::filesystem::exists(fresh.path / "ota_job_state.json"));
    faults->replace = -1;
    OtaSlotState bad{"slot_a", "slot_a", "slot_a", "1", "1"};
    EXPECT_EQ(OtaJobService::open(file_test::files(fresh.path), bad, &maint).error, JobServiceOpenError::invalid_initial_slots);
}

// ---------------------------------------------------------------- 6
TEST_F(Rl07, ProgressUpdateNoDiskChurnAndStatusJson) {
    JobServiceOptions opt;
    opt.progress_persist_step_percent = 25;
    open(opt);
    ASSERT_EQ(svc->submit_job(offer("job-1"), tick()).status, 201);
    ASSERT_EQ(svc->begin_download("job-1", tick()).status, 200);
    const int base = faults->replace_calls.load();
    for (std::uint64_t bytes = 10; bytes <= 240; bytes += 10) {
        const auto r = svc->update_download_progress("job-1", bytes, tick());
        ASSERT_EQ(r.status, 200) << r.reason;
    }
    EXPECT_EQ(faults->replace_calls.load(), base) << "24 progress updates below the threshold must not write";
    EXPECT_EQ(svc->current_job().progress_percent, 24U);
    ASSERT_EQ(svc->update_download_progress("job-1", 250, tick()).status, 200);
    EXPECT_EQ(faults->replace_calls.load(), base + 1);
    EXPECT_EQ(svc->update_download_progress("job-1", 260, tick()).status, 200);
    EXPECT_EQ(faults->replace_calls.load(), base + 1);
    EXPECT_EQ(svc->update_download_progress("job-1", 100, tick()).status, 400) << "not monotonic";
    EXPECT_EQ(svc->update_download_progress("job-1", 5000, tick()).status, 400) << "exceeds artifact";
    EXPECT_EQ(svc->update_download_progress("nope", 270, tick()).status, 404);
    EXPECT_EQ(faults->replace_calls.load(), base + 1);

    const auto j = json::parse(svc->format_status_json());
    for (const char* k : {"current_version", "last_good_version", "active_slot", "inactive_slot", "last_good_slot",
             "candidate_version", "current_job", "recent_jobs"}) {
        EXPECT_TRUE(j.contains(k)) << k;
    }
    EXPECT_EQ(j["candidate_version"], "1.1.0");
    EXPECT_EQ(j["current_job"]["progress_percent"], 26);
    const std::string text = svc->format_status_json();
    for (const auto& needle : {root.path.string(), std::string("/tmp"), std::string("/dev"), std::string("password"),
             std::string("secret"), std::string("token"), std::string("ota_job_state")}) {
        EXPECT_EQ(text.find(needle), std::string::npos) << needle;
    }
    // Idle: candidate_version rỗng, current_job null.
    file_test::TempRoot fresh;
    auto o = OtaJobService::open(file_test::files(fresh.path), slots(), &maint);
    ASSERT_TRUE(o.ok());
    const auto idle = json::parse(o.service->format_status_json());
    EXPECT_EQ(idle["candidate_version"], "");
    EXPECT_TRUE(idle["current_job"].is_null());
    EXPECT_TRUE(idle["recent_jobs"].empty());
}

// ---------------------------------------------------------------- 7
TEST_F(Rl07, ReadersNeverBlockedWhileHandshakeInFlight) {
    open();
    to_preflight("job-1");
    maint.delay_ms = 400;
    std::thread owner([&] { (void)svc->trigger_maintenance("job-1", 9000, tick()); });
    while (!maint.in_hold.load()) { std::this_thread::yield(); }
    const auto start = std::chrono::steady_clock::now();
    const auto cur = svc->current_job();
    const auto got = svc->get_job("job-1");
    const auto text = svc->format_status_json();
    const auto slots_now = svc->current_slots();
    const auto recent = svc->recent_jobs();
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start);
    EXPECT_TRUE(maint.in_hold.load()) << "reads must have finished during the handshake";
    EXPECT_LT(elapsed.count(), 150);
    EXPECT_EQ(cur.stage, JobStage::waiting_maintenance);
    EXPECT_EQ(got.snapshot.stage, JobStage::waiting_maintenance);
    EXPECT_FALSE(text.empty());
    EXPECT_FALSE(slots_now.active_slot.empty());
    EXPECT_TRUE(recent.empty());
    owner.join();
    EXPECT_EQ(svc->current_job().stage, JobStage::installing);
}

TEST_F(Rl07, ConcurrencyStatusReadDuringHandshakeAndTransitionsTSan) {
    open();
    maint.delay_ms = 3;
    std::atomic<bool> stop{false};
    std::atomic<long> reads{0}, bad{0};
    auto reader = [&] {
        while (!stop.load()) {
            const auto cur = svc->current_job();
            const auto got = svc->get_job(cur.job_id);
            const auto text = svc->format_status_json();
            const auto recent = svc->recent_jobs();
            const auto slots_now = svc->current_slots();
            if (text.empty() || slots_now.active_slot.empty() || !json::accept(text)) { ++bad; }
            if (!cur.job_id.empty() && got.status != 200 && got.status != 404) { ++bad; }
            (void)recent;
            ++reads;
        }
    };
    std::thread r1(reader), r2(reader);
    for (int i = 1; i <= 3; ++i) {
        const std::string id = "job-" + std::to_string(i);
        full_cycle(id, "1." + std::to_string(i) + ".0");
        ASSERT_TRUE(svc->reset_to_idle().accepted);
        if (i == 2) {
            maint.script = {{MaintenanceDecision::deferred_unsafe_state, false, "x"}};
            to_preflight("job-x", JobSource::mqtt, "1.9.0");
            EXPECT_EQ(svc->trigger_maintenance("job-x", 1, tick()).status, 409);
            EXPECT_TRUE(svc->cancel_job("job-x", "operator", tick()).accepted);
            EXPECT_TRUE(svc->reset_to_idle().accepted);
        }
    }
    stop = true;
    r1.join();
    r2.join();
    EXPECT_EQ(bad.load(), 0);
    EXPECT_GT(reads.load(), 0);
    EXPECT_EQ(svc->current_slots().current_version, "1.3.0");
    EXPECT_GE(svc->recent_jobs().size(), 4U);
    EXPECT_TRUE(tmp_files().empty());
}
}  // namespace
}  // namespace sbk::edge::update
