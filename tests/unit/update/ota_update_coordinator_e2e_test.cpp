// RL07 / Đường 1 · Mục 2B: OtaUpdateCoordinator nối OtaJobService + SeqpacketMaintenanceClient + ConfirmationOwner.
// Dùng LinuxDurableFiles thật, socketpair(AF_UNIX, SOCK_SEQPACKET) thật, TrialJournal thật và FileTrialBackend thật.
#include <sbk_edge/update/ota_update_coordinator.hpp>
#include <sbk_edge/update/runtime_maintenance_client.hpp>
#include <sbk_edge/update/development/file_backend.hpp>
#include "support/durable_test_support.hpp"

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <array>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

namespace sbk::edge::update {
namespace {
using nlohmann::json;
using development::FileTrialBackend;
using development::LabAdmission;
using development::LabPlatformContext;

const std::string boot_hex = "a1b2c3d4e5f60718293a4b5c6d7e8f90";

std::int64_t steady_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
std::size_t open_fd_count() {
    std::size_t n = 0;
    for ([[maybe_unused]] const auto& e : std::filesystem::directory_iterator("/proc/self/fd")) { ++n; }
    return n;
}

OtaSlotState slots() { return {"slot_a", "slot_b", "slot_a", "1.0.0", "1.0.0"}; }
OtaJobOffer offer(const std::string& id) {
    OtaJobOffer o;
    o.job_id = id; o.idempotency_key = "key-" + id; o.source = JobSource::web; o.release_id = "rel-" + id;
    o.target_version = "1.1.0"; o.artifact_sha256 = std::string(64, 'a'); o.artifact_bytes = 1000; o.max_boot_attempts = 3;
    return o;
}
TrialHealthGateInput healthy_gate() {
    TrialHealthGateInput in;
    in.data_writable = in.hardware_resolved = in.config_schema_valid = in.services_ipc_ready = in.runtime_heartbeat_ok = true;
    in.required_bus_ok = in.binding_matches_job = in.stable_window_elapsed = true;
    return in;
}

// Runtime giả nói wire protocol seqpacket-lab-v1: trả lời mỗi gói bằng handler(request, index).
class FakeRuntime {
public:
    using Handler = std::function<std::string(const json&, int)>;
    FakeRuntime(int fd, Handler handler) : fd_(fd), handler_(std::move(handler)), thread_([this] { run(); }) {}
    ~FakeRuntime() {
        stop_ = true;
        thread_.join();
        (void)::close(fd_);
    }
    [[nodiscard]] int requests() const { return count_.load(); }

private:
    void run() {
        while (!stop_.load()) {
            pollfd pfd{fd_, POLLIN, 0};
            if (::poll(&pfd, 1, 10) <= 0) { continue; }
            std::array<char, 1024> bytes{};
            const auto n = ::recv(fd_, bytes.data(), bytes.size(), MSG_DONTWAIT);
            if (n <= 0) { return; }
            auto request = json::parse(bytes.data(), bytes.data() + n, nullptr, false);
            if (!request.is_object()) { return; }
            const auto reply = handler_(request, ++count_);
            (void)::send(fd_, reply.data(), reply.size(), MSG_NOSIGNAL);
        }
    }
    int fd_;
    Handler handler_;
    std::atomic<bool> stop_{false};
    std::atomic<int> count_{0};
    std::thread thread_;
};
std::string with_state(json request, const char* state) {
    request["state"] = state;
    return request.dump();
}

class TestClock final : public UpdateClock {
public:
    ClockPair value{1000, 1100};
    std::optional<ClockPair> now() const noexcept override { return value; }
    void advance(std::int64_t n) { value.monotonic_ms += n; value.boottime_ms += n; }
};
class Ids final : public UpdateOperationIds {
public:
    std::optional<Identity> next(const UpdateWindow&) override { return Identity{10}; }
};
// Bọc FileTrialBackend để giả lập backend chưa trả receipt (confirm không ra kết quả).
class GateBackend final : public UpdateBackend {
public:
    explicit GateBackend(FileTrialBackend& inner) : inner_(inner) {}
    BackendObservation inspect(const UpdateWindow& w) override { return inner_.inspect(w); }
    BackendAction confirm(const TrialBinding& b, const Identity& op, const UpdateWindow& w) override {
        return block_confirm.load() ? BackendAction::indeterminate : inner_.confirm(b, op, w);
    }
    BackendAction request_rollback(const TrialBinding& b, const Identity& op, const UpdateWindow& w) override {
        return inner_.request_rollback(b, op, w);
    }
    std::atomic<bool> block_confirm{false};
private:
    FileTrialBackend& inner_;
};

LabAdmission admission() {
    return {{{1}, {2}, {3}, {4}, {5}, {6}, 1, "rootfs.1"}, {}, {1000, 1100}, development::ServiceContext{{7}, {8}, {9}}};
}

struct Env {
    explicit Env(FakeRuntime::Handler handler) {
        int fds[2];
        EXPECT_EQ(::socketpair(AF_UNIX, SOCK_SEQPACKET, 0, fds), 0);
        SeqpacketMaintenanceOptions options;
        options.boot_id = boot_hex;
        client = std::make_unique<SeqpacketMaintenanceClient>(fds[0], options);
        runtime = std::make_unique<FakeRuntime>(fds[1], std::move(handler));
        open_jobs();
    }
    ~Env() {
        close_trial();
        coordinator.reset();
        svc.reset();
    }
    void open_jobs() {
        coordinator.reset();
        svc.reset();
        auto r = OtaJobService::open(file_test::files(job_root.path), slots(), client.get());
        ASSERT_TRUE(r.ok()) << r.detail;
        svc = std::move(r.service);
        coordinator = std::make_unique<OtaUpdateCoordinator>(*svc, owner.get());
    }
    UpdateWindow window() { return {clock, clock.value, clock.value.monotonic_ms + 500, 5, {}}; }
    void close_trial() {
        if (coordinator) { coordinator->set_confirmation_owner(nullptr); }
        owner.reset(); journal.reset(); gate.reset(); backend.reset();
    }
    // fresh: provisioning boot trial mới; ngược lại resume sau "reboot" trên cùng thư mục đĩa.
    void open_trial(bool fresh) {
        close_trial();
        backend = std::make_unique<FileTrialBackend>(file_test::files(backend_root.path), a, [this] { return current; });
        ASSERT_TRUE(backend->open(window(), fresh));
        gate = std::make_unique<GateBackend>(*backend);
        journal = std::make_unique<TrialJournal>(file_test::files(journal_root.path));
        owner = std::make_unique<ConfirmationOwner>(*journal, *gate, clock, ids);
        const auto report = fresh ? owner->enroll(true) : owner->resume();
        if (fresh) { ASSERT_EQ(report.phase, ConfirmationPhase::waiting_health); }
        coordinator->set_confirmation_owner(owner.get());
    }
    std::int64_t tick() { return now_ += 10; }
    void to_boot_trial(const std::string& id) {
        auto& c = *coordinator;
        ASSERT_EQ(c.submit_job(offer(id), tick()).status, 201);
        ASSERT_EQ(c.begin_download(id, tick()).status, 200);
        ASSERT_EQ(c.complete_download_and_verify(id, std::string(64, 'a'), 1000, true, tick()).status, 200);
        ASSERT_EQ(c.record_preflight(id, {true, true, true, true, true, true, "ok"}, tick()).snapshot.stage, JobStage::preflight_passed);
        const auto trig = c.trigger_maintenance(id, steady_ms() + 900, steady_ms());
        ASSERT_EQ(trig.status, 200) << trig.reason;
        ASSERT_TRUE(c.record_install_result(id, true, "", "", tick()).accepted);
        const auto cur = svc->current_job();
        ASSERT_TRUE(c.enter_boot_trial(id, cur.target_slot, cur.target_version, tick()).accepted);
    }
    TrialHealthProof proof() {
        ++sequence;
        return {a.binding, {20}, {21}, sequence, clock.value.monotonic_ms, true, true, true, true, true};
    }
    // Một nhịp: tiến đồng hồ 1 s rồi báo proof khỏe.
    CoordinatorActionResult beat(const std::string& id, const TrialHealthGateInput& gate_input = healthy_gate()) {
        clock.advance(1000);
        const auto p = proof();
        return coordinator->reconcile_boot_trial(id, &p, gate_input, tick());
    }

    file_test::TempRoot job_root, journal_root, backend_root;
    TestClock clock;
    Ids ids;
    LabAdmission a = admission();
    std::optional<LabPlatformContext> current = LabPlatformContext{a.binding.boot, {a.binding.hardware, a.binding.config, a.binding.data}};
    std::unique_ptr<SeqpacketMaintenanceClient> client;
    std::unique_ptr<FakeRuntime> runtime;
    std::unique_ptr<OtaJobService> svc;
    std::unique_ptr<FileTrialBackend> backend;
    std::unique_ptr<GateBackend> gate;
    std::unique_ptr<TrialJournal> journal;
    std::unique_ptr<ConfirmationOwner> owner;
    std::unique_ptr<OtaUpdateCoordinator> coordinator;
    std::uint64_t sequence{};
    std::int64_t now_{0};
};

FakeRuntime::Handler held() { return [](const json& r, int) { return with_state(r, "held"); }; }

// ---------------------------------------------------------------- 1
TEST(OtaCoordinatorE2e, HappyPathFullLifecycleAcrossReboot) {
    Env env([](const json& r, int index) { return with_state(r, index <= 2 ? "pending" : "held"); });
    auto& c = *env.coordinator;
    const std::string id = "job-1";
    ASSERT_EQ(c.submit_job(offer(id), env.tick()).status, 201);
    ASSERT_EQ(c.begin_download(id, env.tick()).status, 200);
    ASSERT_EQ(c.complete_download_and_verify(id, std::string(64, 'a'), 1000, true, env.tick()).status, 200);
    ASSERT_EQ(c.record_preflight(id, {true, true, true, true, true, true, "ok"}, env.tick()).snapshot.stage, JobStage::preflight_passed);
    const auto trig = c.trigger_maintenance(id, steady_ms() + 900, steady_ms());
    ASSERT_EQ(trig.status, 200) << trig.reason;
    EXPECT_EQ(trig.snapshot.stage, JobStage::installing);
    EXPECT_EQ(env.runtime->requests(), 3);
    ASSERT_EQ(c.record_install_result(id, true, "", "", env.tick()).snapshot.stage, JobStage::pending_reboot);

    // Reboot: mở lại OtaJobService trên cùng thư mục đĩa.
    env.open_jobs();
    ASSERT_EQ(env.svc->current_job().stage, JobStage::pending_reboot);
    const auto cur = env.svc->current_job();
    ASSERT_TRUE(env.coordinator->enter_boot_trial(id, cur.target_slot, cur.target_version, env.tick()).accepted);
    env.open_trial(true);
    auto& co = *env.coordinator;

    auto first = env.beat(id);
    EXPECT_EQ(first.coordinator_detail, "waiting_health");
    EXPECT_EQ(first.job_response.snapshot.stage, JobStage::boot_trial);
    EXPECT_FALSE(first.backend_confirmed);

    // Reboot giữa chừng: đóng và mở lại journal/backend/owner trên cùng thư mục.
    env.open_trial(false);
    CoordinatorActionResult last;
    for (int i = 0; i < 10 && !last.backend_confirmed; ++i) {
        last = env.beat(id);
        if (!last.backend_confirmed) { EXPECT_EQ(env.svc->current_job().stage, JobStage::boot_trial); }
    }
    ASSERT_TRUE(last.backend_confirmed) << last.coordinator_detail;
    EXPECT_EQ(last.coordinator_detail, "confirmed_with_receipt");
    ASSERT_TRUE(last.confirmation.has_value());
    EXPECT_EQ(last.confirmation->phase, ConfirmationPhase::confirmed);
    EXPECT_EQ(last.job_response.snapshot.stage, JobStage::confirmed);
    EXPECT_EQ(env.backend->inspect(env.window()).phase, BackendPhase::confirmed);
    EXPECT_EQ(co.snapshot().confirmation_phase, ConfirmationPhase::confirmed);

    ASSERT_EQ(co.mark_reported(id, env.tick()).snapshot.stage, JobStage::reported);
    EXPECT_EQ(co.reset_to_idle().snapshot.stage, JobStage::idle);
    const auto done = env.svc->current_slots();
    EXPECT_EQ(done.active_slot, "slot_b");
    EXPECT_EQ(done.last_good_slot, "slot_b");
    EXPECT_EQ(done.current_version, "1.1.0");
    env.open_jobs();  // bền qua restart
    EXPECT_EQ(env.svc->current_slots().active_slot, "slot_b");
}

// ---------------------------------------------------------------- 2
TEST(OtaCoordinatorE2e, NeverConfirmsWithoutBackendReceipt) {
    Env env(held());
    env.to_boot_trial("job-1");
    env.open_trial(true);
    // waiting_health: gate đầy đủ nhưng owner chưa đủ thời gian khỏe.
    for (int i = 0; i < 3; ++i) {
        const auto r = env.beat("job-1");
        EXPECT_FALSE(r.backend_confirmed);
        EXPECT_EQ(r.job_response.snapshot.stage, JobStage::boot_trial);
        EXPECT_EQ(r.confirmation->phase, ConfirmationPhase::waiting_health);
    }
    // backend không trả receipt: dù health đủ, job không bao giờ sang confirmed.
    env.gate->block_confirm = true;
    for (int i = 0; i < 10; ++i) {
        const auto r = env.beat("job-1");
        EXPECT_FALSE(r.backend_confirmed) << r.coordinator_detail;
        EXPECT_EQ(env.svc->current_job().stage, JobStage::boot_trial);
        EXPECT_NE(r.confirmation->phase, ConfirmationPhase::confirmed);
    }
    EXPECT_EQ(env.backend->inspect(env.window()).phase, BackendPhase::trial);
    // backend hoạt động lại và owner khôi phục (resume sau restart): có receipt thì mới confirmed.
    env.gate->block_confirm = false;
    env.open_trial(false);
    CoordinatorActionResult last;
    for (int i = 0; i < 10 && !last.backend_confirmed; ++i) { last = env.beat("job-1"); }
    EXPECT_TRUE(last.backend_confirmed);
    EXPECT_EQ(env.svc->current_job().stage, JobStage::confirmed);
}

// ---------------------------------------------------------------- 3
TEST(OtaCoordinatorE2e, RollbackWithBackendReceiptKeepsLastGoodSlot) {
    Env env(held());
    env.to_boot_trial("job-1");
    env.open_trial(true);
    ASSERT_EQ(env.beat("job-1").coordinator_detail, "waiting_health");
    env.clock.advance(1000);
    auto requested = env.coordinator->request_trial_rollback("job-1", env.tick());
    EXPECT_EQ(requested.coordinator_detail, "rollback_pending_backend_receipt");
    EXPECT_FALSE(requested.backend_rolled_back);
    EXPECT_EQ(env.svc->current_job().stage, JobStage::boot_trial) << "chưa có receipt thì chưa ghi rollback";
    EXPECT_EQ(env.backend->inspect(env.window()).phase, BackendPhase::rollback_pending);

    // Boot lại vào slot dự phòng, backend xác nhận receipt rollback.
    ++env.current->boot[0];
    env.current->active = *env.a.fallback;
    ASSERT_EQ(env.backend->complete_rollback(env.window()), BackendAction::accepted);
    env.clock.advance(1000);
    const auto r = env.coordinator->reconcile_boot_trial("job-1", nullptr, healthy_gate(), env.tick());
    EXPECT_TRUE(r.backend_rolled_back) << r.coordinator_detail;
    EXPECT_EQ(r.coordinator_detail, "rollback_recorded");
    EXPECT_EQ(r.job_response.snapshot.stage, JobStage::rollback);
    EXPECT_EQ(env.svc->current_slots().active_slot, "slot_a");
    EXPECT_EQ(env.svc->current_slots().last_good_slot, "slot_a");
    EXPECT_EQ(env.svc->current_slots().last_good_version, "1.0.0");
}

TEST(OtaCoordinatorE2e, HealthDeadlineRequestsBackendRollbackNeverConfirms) {
    Env env(held());
    env.to_boot_trial("job-1");
    env.open_trial(true);
    auto bad = healthy_gate();
    bad.health_deadline_exceeded = true;
    const auto r = env.beat("job-1", bad);
    EXPECT_FALSE(r.backend_confirmed);
    EXPECT_EQ(env.backend->inspect(env.window()).phase, BackendPhase::rollback_pending);
    // B1: backend mới ở rollback_pending (slot dự phòng chưa boot) => job vẫn boot_trial, chưa ghi rollback.
    EXPECT_EQ(r.coordinator_detail, "rollback_pending_backend_receipt");
    EXPECT_FALSE(r.backend_rolled_back);
    EXPECT_EQ(r.job_response.snapshot.stage, JobStage::boot_trial);
    EXPECT_EQ(env.svc->current_slots().active_slot, "slot_b") << "slot thử vẫn là active; chưa về slot A khi chưa có receipt";
    EXPECT_EQ(env.svc->current_slots().last_good_slot, "slot_a");

    // Lặp lại khi vẫn chưa có receipt: vẫn chờ, không 409 not_in_boot_trial.
    const auto again = env.beat("job-1", bad);
    EXPECT_EQ(again.job_response.status, 200) << again.coordinator_detail;
    EXPECT_EQ(env.svc->current_job().stage, JobStage::boot_trial);

    // Slot A boot thật và backend có receipt rolled_back => lần đối soát sau ghi rollback, không 409.
    ++env.current->boot[0];
    env.current->active = *env.a.fallback;
    ASSERT_EQ(env.backend->complete_rollback(env.window()), BackendAction::accepted);
    env.clock.advance(1000);
    const auto done = env.coordinator->reconcile_boot_trial("job-1", nullptr, bad, env.tick());
    EXPECT_NE(done.job_response.status, 409) << done.job_response.reason;
    EXPECT_TRUE(done.backend_rolled_back) << done.coordinator_detail;
    EXPECT_EQ(done.coordinator_detail, "rollback_recorded");
    EXPECT_EQ(done.job_response.snapshot.stage, JobStage::rollback);
    EXPECT_EQ(env.svc->current_slots().active_slot, "slot_a");
    EXPECT_EQ(env.svc->current_slots().last_good_slot, "slot_a");
    EXPECT_EQ(env.svc->current_slots().last_good_version, "1.0.0");
}

// B2 ca 2a: proof hợp lệ nhưng binding lệch job => 409 và backend không bị confirm (không split-brain).
TEST(OtaCoordinatorE2e, BindingMismatchNeverFeedsProofOrConfirmsBackend) {
    Env env(held());
    env.to_boot_trial("job-1");
    env.open_trial(true);
    auto mismatch = healthy_gate();
    mismatch.binding_matches_job = false;
    for (int i = 0; i < 12; ++i) {
        const auto r = env.beat("job-1", mismatch);
        EXPECT_EQ(r.job_response.status, 409);
        EXPECT_EQ(r.job_response.reason, "trial_binding_mismatch");
        EXPECT_EQ(r.coordinator_detail, "trial_binding_mismatch");
        EXPECT_FALSE(r.backend_confirmed);
        EXPECT_EQ(env.svc->current_job().stage, JobStage::boot_trial);
        EXPECT_EQ(env.backend->inspect(env.window()).phase, BackendPhase::trial);
    }
    // Binding đúng lại thì xác nhận bình thường (owner chưa bị ô nhiễm bởi các lần lệch).
    CoordinatorActionResult last;
    for (int i = 0; i < 12 && !last.backend_confirmed; ++i) { last = env.beat("job-1"); }
    EXPECT_TRUE(last.backend_confirmed) << last.coordinator_detail;
    EXPECT_EQ(env.svc->current_job().stage, JobStage::confirmed);
}

// B2 ca 2b: backend đã confirmed mà job còn boot_trial (gate chưa đạt) => cờ lỗi không được ghi rollback.
TEST(OtaCoordinatorE2e, ConfirmedBackendNeverRecordsRollbackOnLaterFatalGate) {
    Env env(held());
    env.to_boot_trial("job-1");
    env.open_trial(true);
    auto pending_gate = healthy_gate();
    pending_gate.stable_window_elapsed = false;  // không chết người, job chưa đủ điều kiện confirmed
    for (int i = 0; i < 12 && env.backend->inspect(env.window()).phase != BackendPhase::confirmed; ++i) {
        (void)env.beat("job-1", pending_gate);
    }
    ASSERT_EQ(env.backend->inspect(env.window()).phase, BackendPhase::confirmed);
    ASSERT_EQ(env.svc->current_job().stage, JobStage::boot_trial) << "tiền điều kiện: job chưa confirmed";

    auto fatal = healthy_gate();
    fatal.health_deadline_exceeded = true;
    const auto r = env.beat("job-1", fatal);
    EXPECT_EQ(r.job_response.status, 409);
    EXPECT_EQ(r.job_response.reason, "backend_already_confirmed");
    EXPECT_EQ(r.coordinator_detail, "backend_already_confirmed_gate_conflict");
    EXPECT_TRUE(r.backend_confirmed);
    EXPECT_NE(env.svc->current_job().stage, JobStage::rollback);
    EXPECT_EQ(env.svc->current_job().stage, JobStage::boot_trial);

    // Binding lệch + backend đã confirmed cũng không ghi rollback.
    auto mismatch = healthy_gate();
    mismatch.binding_matches_job = false;
    const auto m = env.beat("job-1", mismatch);
    EXPECT_EQ(m.job_response.reason, "backend_already_confirmed");
    EXPECT_NE(env.svc->current_job().stage, JobStage::rollback);

    // Yêu cầu rollback thủ công khi backend đã confirmed bị chặn fail-closed.
    const auto req = env.coordinator->request_trial_rollback("job-1", env.tick());
    EXPECT_EQ(req.job_response.status, 409);
    EXPECT_EQ(req.job_response.reason, "backend_already_confirmed");
    EXPECT_NE(env.svc->current_job().stage, JobStage::rollback);
}

// ---------------------------------------------------------------- 4
TEST(OtaCoordinatorE2e, FailClosedWithoutOwnerNotAppliedOrNeedsReconcile) {
    Env env(held());
    env.to_boot_trial("job-1");
    {
        const auto r = env.coordinator->reconcile_boot_trial("job-1", nullptr, healthy_gate(), env.tick());
        EXPECT_EQ(r.job_response.status, 503);
        EXPECT_FALSE(r.job_response.accepted);
        EXPECT_EQ(r.coordinator_detail, "confirmation_owner_unavailable");
        EXPECT_FALSE(r.confirmation.has_value());
        EXPECT_EQ(env.svc->current_job().stage, JobStage::boot_trial);
    }
    {
        // Owner mới tạo, chưa enroll: needs_reconcile.
        env.backend = std::make_unique<FileTrialBackend>(file_test::files(env.backend_root.path), env.a, [&env] { return env.current; });
        ASSERT_TRUE(env.backend->open(env.window(), true));
        env.gate = std::make_unique<GateBackend>(*env.backend);
        env.journal = std::make_unique<TrialJournal>(file_test::files(env.journal_root.path));
        env.owner = std::make_unique<ConfirmationOwner>(*env.journal, *env.gate, env.clock, env.ids);
        env.coordinator->set_confirmation_owner(env.owner.get());
        const auto r = env.coordinator->reconcile_boot_trial("job-1", nullptr, healthy_gate(), env.tick());
        EXPECT_FALSE(r.backend_confirmed);
        EXPECT_FALSE(r.job_response.accepted);
        EXPECT_EQ(r.job_response.status, 503);
        EXPECT_EQ(r.coordinator_detail, "confirmation_needs_reconcile");
        EXPECT_EQ(env.svc->current_job().stage, JobStage::boot_trial);
    }
    {
        // Backend báo not_applied sau khi owner gọi confirm.
        class NotAppliedBackend final : public UpdateBackend {
        public:
            explicit NotAppliedBackend(const TrialBinding& b, const TestClock& c) : clock(c) {
                info.binding = b; info.begin = {1000, 1100}; info.current_boot = b.boot; info.max_attempts = 2;
                info.phase = BackendPhase::trial; info.admitted = info.rollback_permitted = true;
            }
            BackendObservation inspect(const UpdateWindow&) override {
                auto out = info; out.sampled_ms = clock.value.monotonic_ms; return out;
            }
            BackendAction confirm(const TrialBinding&, const Identity& op, const UpdateWindow&) override {
                info.phase = BackendPhase::not_applied; info.operation = op; info.rollback_permitted = false;
                return BackendAction::indeterminate;
            }
            BackendAction request_rollback(const TrialBinding&, const Identity&, const UpdateWindow&) override { return BackendAction::rejected; }
            BackendObservation info;
            const TestClock& clock;
        } stub(env.a.binding, env.clock);
        file_test::TempRoot other_journal;
        TrialJournal journal(file_test::files(other_journal.path));
        ConfirmationOwner owner(journal, stub, env.clock, env.ids);
        ASSERT_EQ(owner.enroll(true).phase, ConfirmationPhase::waiting_health);
        env.coordinator->set_confirmation_owner(&owner);
        CoordinatorActionResult r;
        for (int i = 0; i < 10 && env.coordinator->snapshot().confirmation_phase != ConfirmationPhase::not_applied; ++i) { r = env.beat("job-1"); }
        r = env.beat("job-1");
        EXPECT_EQ(r.confirmation->phase, ConfirmationPhase::not_applied);
        EXPECT_EQ(r.coordinator_detail, "confirmation_not_applied");
        EXPECT_FALSE(r.job_response.accepted);
        EXPECT_EQ(r.job_response.status, 409);
        EXPECT_FALSE(r.backend_confirmed);
        EXPECT_EQ(env.svc->current_job().stage, JobStage::boot_trial);
        env.coordinator->set_confirmation_owner(nullptr);
    }
    EXPECT_EQ(env.coordinator->reconcile_boot_trial("no-such-job", nullptr, healthy_gate(), env.tick()).job_response.status, 404);
}

// ---------------------------------------------------------------- 5
TEST(OtaCoordinatorE2e, MaintenanceDeniedAndPendingTimeoutDeferJob) {
    {
        Env env([](const json& r, int) { return with_state(r, "denied"); });
        auto& c = *env.coordinator;
        ASSERT_EQ(c.submit_job(offer("job-1"), env.tick()).status, 201);
        ASSERT_EQ(c.begin_download("job-1", env.tick()).status, 200);
        ASSERT_EQ(c.complete_download_and_verify("job-1", std::string(64, 'a'), 1000, true, env.tick()).status, 200);
        ASSERT_TRUE(c.record_preflight("job-1", {true, true, true, true, true, true, "ok"}, env.tick()).accepted);
        const auto r = c.trigger_maintenance("job-1", steady_ms() + 500, steady_ms());
        EXPECT_EQ(r.status, 409);
        EXPECT_EQ(r.reason, "maintenance_deferred");
        EXPECT_EQ(r.snapshot.stage, JobStage::deferred);
        const auto install = c.record_install_result("job-1", true, "", "", env.tick());
        EXPECT_EQ(install.status, 409);
        EXPECT_FALSE(install.accepted);
        EXPECT_EQ(env.svc->current_job().stage, JobStage::deferred);
    }
    {
        Env env([](const json& r, int) { return with_state(r, "pending"); });
        auto& c = *env.coordinator;
        ASSERT_EQ(c.submit_job(offer("job-1"), env.tick()).status, 201);
        ASSERT_EQ(c.begin_download("job-1", env.tick()).status, 200);
        ASSERT_EQ(c.complete_download_and_verify("job-1", std::string(64, 'a'), 1000, true, env.tick()).status, 200);
        ASSERT_TRUE(c.record_preflight("job-1", {true, true, true, true, true, true, "ok"}, env.tick()).accepted);
        const auto r = c.trigger_maintenance("job-1", steady_ms() + 300, steady_ms());
        EXPECT_EQ(r.status, 409);
        EXPECT_EQ(r.snapshot.stage, JobStage::deferred);
        EXPECT_EQ(r.snapshot.error_code, "maintenance_timed_out");
        EXPECT_GE(env.runtime->requests(), 3);
        EXPECT_FALSE(c.record_install_result("job-1", true, "", "", env.tick()).accepted);
    }
}

// ---------------------------------------------------------------- 6
TEST(OtaCoordinatorE2e, CancelBeforeAndAfterInstallStart) {
    {
        Env env([](const json& r, int) { return with_state(r, "denied"); });
        auto& c = *env.coordinator;
        ASSERT_EQ(c.submit_job(offer("job-1"), env.tick()).status, 201);
        ASSERT_EQ(c.begin_download("job-1", env.tick()).status, 200);
        ASSERT_EQ(c.complete_download_and_verify("job-1", std::string(64, 'a'), 1000, true, env.tick()).status, 200);
        ASSERT_TRUE(c.record_preflight("job-1", {true, true, true, true, true, true, "ok"}, env.tick()).accepted);
        ASSERT_EQ(c.trigger_maintenance("job-1", steady_ms() + 500, steady_ms()).snapshot.stage, JobStage::deferred);
        const auto cancel = c.cancel_job("job-1", "operator", env.tick());
        EXPECT_EQ(cancel.status, 200) << cancel.reason;
        EXPECT_EQ(cancel.snapshot.stage, JobStage::cancelled);
        EXPECT_GE(env.client->release_count(), 1U);
    }
    {
        Env env(held());
        auto& c = *env.coordinator;
        ASSERT_EQ(c.submit_job(offer("job-1"), env.tick()).status, 201);
        ASSERT_EQ(c.begin_download("job-1", env.tick()).status, 200);
        ASSERT_EQ(c.complete_download_and_verify("job-1", std::string(64, 'a'), 1000, true, env.tick()).status, 200);
        ASSERT_TRUE(c.record_preflight("job-1", {true, true, true, true, true, true, "ok"}, env.tick()).accepted);
        ASSERT_EQ(c.trigger_maintenance("job-1", steady_ms() + 500, steady_ms()).snapshot.stage, JobStage::installing);
        const auto cancel = c.cancel_job("job-1", "late", env.tick());
        EXPECT_EQ(cancel.status, 409);
        EXPECT_EQ(cancel.reason, "cancel_forbidden_after_install_start");
        EXPECT_EQ(env.svc->current_job().stage, JobStage::installing);
    }
}

// ---------------------------------------------------------------- 7
TEST(OtaCoordinatorE2e, NoFdLeakAndNoPathOrSecretInStatus) {
    const auto fds_before = open_fd_count();
    {
        Env env(held());
        env.to_boot_trial("job-1");
        env.open_trial(true);
        CoordinatorActionResult last;
        for (int i = 0; i < 10 && !last.backend_confirmed; ++i) { last = env.beat("job-1"); }
        ASSERT_TRUE(last.backend_confirmed);
        std::string text = env.coordinator->format_status_json() + last.coordinator_detail + last.job_response.reason +
            last.job_response.snapshot.error_detail;
        EXPECT_EQ(text.find("/tmp"), std::string::npos);
        EXPECT_EQ(text.find("/dev"), std::string::npos);
        EXPECT_EQ(text.find(env.job_root.path.string()), std::string::npos);
        EXPECT_EQ(text.find(env.backend_root.path.string()), std::string::npos);
        EXPECT_EQ(text.find("sbk-pl06"), std::string::npos);
    }
    EXPECT_EQ(open_fd_count(), fds_before);
}

}  // namespace
}  // namespace sbk::edge::update
