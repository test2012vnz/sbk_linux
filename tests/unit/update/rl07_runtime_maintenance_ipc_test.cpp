// RL07 / Chặng 2B: SeqpacketMaintenanceClient nối OtaJobService với một Runtime giả lập qua socketpair(AF_UNIX,
// SOCK_SEQPACKET) thật. Peer giả lập nói đúng wire protocol seqpacket-lab-v1 của LabOtaMaintenance (5 trường +
// "state"); OtaJobService ghi bền trên LinuxDurableFiles thật.
#include <sbk_edge/update/runtime_maintenance_client.hpp>
#include "support/durable_test_support.hpp"

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <openssl/evp.h>

#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#include <fcntl.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace sbk::edge::update {
namespace {
using nlohmann::json;
using namespace std::chrono_literals;

const std::string boot_hex = "a1b2c3d4e5f60718293a4b5c6d7e8f90";

std::int64_t steady_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
bool is_token(const std::string& v) {
    return v.size() == 32 && v != std::string(32, '0') &&
        std::all_of(v.begin(), v.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}
std::string sha_prefix(const std::string& text) {
    std::array<unsigned char, EVP_MAX_MD_SIZE> d{};
    unsigned n = 0;
    EXPECT_EQ(EVP_Digest(text.data(), text.size(), d.data(), &n, EVP_sha256(), nullptr), 1);
    static constexpr char hex[] = "0123456789abcdef";
    std::string out;
    for (std::size_t i = 0; i < 16; ++i) { out.push_back(hex[d[i] >> 4U]); out.push_back(hex[d[i] & 0xFU]); }
    return out;
}

OtaSlotState slots() { return {"slot_a", "slot_b", "slot_a", "1.0.0", "1.0.0"}; }
OtaJobOffer offer(const std::string& id) {
    OtaJobOffer o;
    o.job_id = id; o.idempotency_key = "key-" + id; o.source = JobSource::web; o.release_id = "rel-" + id;
    o.target_version = "1.1.0"; o.artifact_sha256 = std::string(64, 'a'); o.artifact_bytes = 1000; o.max_boot_attempts = 3;
    return o;
}

// Runtime giả: trả lời mỗi gói bằng handler; nullopt = đóng socket ngay. Ghi lại mọi request.
class FakeRuntime {
public:
    using Handler = std::function<std::optional<std::string>(const json& request, int index)>;
    FakeRuntime(int fd, Handler handler) : fd_(fd), handler_(std::move(handler)), thread_([this] { run(); }) {}
    ~FakeRuntime() {
        stop_ = true;
        thread_.join();
        if (fd_ >= 0) { (void)::close(fd_); }
    }
    FakeRuntime(const FakeRuntime&) = delete;
    FakeRuntime& operator=(const FakeRuntime&) = delete;
    [[nodiscard]] int requests() const { return count_.load(); }
    [[nodiscard]] bool protocol_ok() const { return protocol_ok_.load(); }
    [[nodiscard]] std::vector<json> seen() {
        std::lock_guard lock(mutex_);
        return seen_;
    }

private:
    void run() {
        while (!stop_.load() && fd_ >= 0) {
            pollfd pfd{fd_, POLLIN, 0};
            if (::poll(&pfd, 1, 10) <= 0) { continue; }
            std::array<char, 1024> bytes{};
            const auto n = ::recv(fd_, bytes.data(), bytes.size(), MSG_DONTWAIT);
            if (n <= 0) { return; }
            const auto request = json::parse(bytes.data(), bytes.data() + n, nullptr, false);
            if (!request.is_object() || request.size() != 5 || request.value("op", "") != "hold" ||
                request.value("boot", "") != boot_hex || !is_token(request.value("job", "")) ||
                !is_token(request.value("operation", "")) || !request.contains("deadline_ms") ||
                !request["deadline_ms"].is_number_unsigned() ||
                request["deadline_ms"].get<std::int64_t>() > steady_ms() + 1000) {
                protocol_ok_ = false;
            }
            {
                std::lock_guard lock(mutex_);
                seen_.push_back(request);
            }
            const int index = ++count_;
            const auto reply = handler_(request, index);
            if (!reply) {
                (void)::close(fd_);
                fd_ = -1;
                return;
            }
            (void)::send(fd_, reply->data(), reply->size(), MSG_NOSIGNAL);
        }
    }
    int fd_;
    Handler handler_;
    std::atomic<bool> stop_{false}, protocol_ok_{true};
    std::atomic<int> count_{0};
    std::mutex mutex_;
    std::vector<json> seen_;
    std::thread thread_;
};

std::string with_state(json request, const char* state) {
    request["state"] = state;
    return request.dump();
}

struct Harness {
    explicit Harness(FakeRuntime::Handler handler, SeqpacketMaintenanceOptions options = {}) {
        int fds[2];
        EXPECT_EQ(::socketpair(AF_UNIX, SOCK_SEQPACKET, 0, fds), 0);
        options.boot_id = boot_hex;
        client = std::make_unique<SeqpacketMaintenanceClient>(fds[0], std::move(options));
        runtime = std::make_unique<FakeRuntime>(fds[1], std::move(handler));
        open();
    }
    ~Harness() {
        svc.reset();
        runtime.reset();
    }
    void open() {
        svc.reset();
        auto r = OtaJobService::open(file_test::files(root.path), slots(), client.get());
        EXPECT_TRUE(r.ok()) << r.detail;
        svc = std::move(r.service);
    }
    void to_preflight(const std::string& id) {
        EXPECT_EQ(svc->submit_job(offer(id), 1).status, 201);
        EXPECT_EQ(svc->begin_download(id, 2).status, 200);
        EXPECT_EQ(svc->complete_download_and_verify(id, std::string(64, 'a'), 1000, true, 3).status, 200);
        EXPECT_EQ(svc->record_preflight(id, {true, true, true, true, true, true, "ok"}, 4).snapshot.stage, JobStage::preflight_passed);
    }
    JobApiResponse trigger(const std::string& id, std::int64_t window_ms) {
        return svc->trigger_maintenance(id, steady_ms() + window_ms, steady_ms());
    }
    file_test::TempRoot root;
    std::unique_ptr<SeqpacketMaintenanceClient> client;
    std::unique_ptr<FakeRuntime> runtime;
    std::unique_ptr<OtaJobService> svc;
};

void expect_fail_closed(Harness& h, const JobApiResponse& r, const std::string& code, const std::string& detail) {
    EXPECT_EQ(r.status, 409);
    EXPECT_FALSE(r.accepted);
    EXPECT_EQ(r.reason, "maintenance_deferred");
    EXPECT_EQ(r.snapshot.stage, JobStage::deferred);
    EXPECT_EQ(r.snapshot.error_code, code);
    EXPECT_EQ(r.snapshot.error_detail, detail);
    EXPECT_NE(h.svc->current_job().stage, JobStage::installing);
}

// ---------------------------------------------------------------- 1
TEST(Rl07RuntimeIpc, TokenNormalizationAndSocketValidation) {
    const std::string valid = "0123456789abcdef0123456789abcdef";
    EXPECT_EQ(normalize_maintenance_token(maintenance_job_domain, valid), valid);
    const auto hashed = normalize_maintenance_token(maintenance_job_domain, "job-1");
    EXPECT_TRUE(is_token(hashed));
    EXPECT_EQ(hashed, normalize_maintenance_token(maintenance_job_domain, "job-1")) << "deterministic";
    EXPECT_EQ(hashed, sha_prefix("sbk.ota.maintenance.job.v1:job-1"));
    EXPECT_NE(hashed, normalize_maintenance_token(maintenance_operation_domain, "job-1")) << "domain separated";
    EXPECT_EQ(normalize_maintenance_token(maintenance_operation_domain, "job-1"), sha_prefix("sbk.ota.maintenance.op.v1:job-1"));
    for (const std::string& bad : {std::string(32, '0'), std::string("0123456789ABCDEF0123456789ABCDEF"), std::string("abc"),
             std::string(""), std::string(33, 'a')}) {
        const auto out = normalize_maintenance_token(maintenance_job_domain, bad);
        EXPECT_TRUE(is_token(out)) << bad;
        EXPECT_NE(out, bad);
    }

    auto fd_open = [](int fd) { return ::fcntl(fd, F_GETFD) != -1; };
    EXPECT_THROW(SeqpacketMaintenanceClient(-1), std::invalid_argument);
    int stream[2];
    ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, stream), 0);
    EXPECT_THROW(SeqpacketMaintenanceClient(stream[0], {boot_hex}), std::invalid_argument);
    EXPECT_FALSE(fd_open(stream[0])) << "rejected fd is closed";
    (void)::close(stream[1]);

    auto make_pair = [](int fds[2]) { ASSERT_EQ(::socketpair(AF_UNIX, SOCK_SEQPACKET, 0, fds), 0); };
    int p[2];
    for (const std::string& boot : {std::string("not-a-boot-id"), std::string(32, '0'), std::string("A1B2C3D4E5F60718293A4B5C6D7E8F90")}) {
        make_pair(p);
        EXPECT_THROW(SeqpacketMaintenanceClient(p[0], {boot}), std::invalid_argument) << boot;
        (void)::close(p[1]);
    }
    for (int variant = 0; variant < 6; ++variant) {
        make_pair(p);
        SeqpacketMaintenanceOptions o;
        o.boot_id = boot_hex;
        if (variant == 0) { o.max_hold_window_ms = 9; }
        if (variant == 1) { o.max_hold_window_ms = 10'001; }
        if (variant == 2) { o.poll_interval_ms = 0; }
        if (variant == 3) { o.poll_interval_ms = 251; }
        if (variant == 4) { o.io_timeout_ms = 4; }
        if (variant == 5) { o.io_timeout_ms = 1001; }
        EXPECT_THROW(SeqpacketMaintenanceClient(p[0], o), std::invalid_argument) << variant;
        (void)::close(p[1]);
    }
    make_pair(p);
    SeqpacketMaintenanceOptions uid;
    uid.boot_id = boot_hex;
    uid.verify_peer_uid = true;
    uid.expected_peer_uid = static_cast<std::uint32_t>(::geteuid()) + 1;
    EXPECT_THROW(SeqpacketMaintenanceClient(p[0], uid), std::invalid_argument);
    (void)::close(p[1]);

    make_pair(p);
    uid.expected_peer_uid = static_cast<std::uint32_t>(::geteuid());
    {
        SeqpacketMaintenanceClient ok(p[0], uid);
        EXPECT_TRUE(fd_open(p[0]));
        EXPECT_NE(::fcntl(p[0], F_GETFD) & FD_CLOEXEC, 0);
    }
    EXPECT_FALSE(fd_open(p[0])) << "fd closed on destroy";
    (void)::close(p[1]);

    make_pair(p);
    {
        SeqpacketMaintenanceOptions keep;
        keep.boot_id = boot_hex;
        keep.close_fd_on_destroy = false;
        SeqpacketMaintenanceClient borrowed(p[0], keep);
    }
    EXPECT_TRUE(fd_open(p[0])) << "borrowed fd stays open";
    (void)::close(p[0]);
    (void)::close(p[1]);

    make_pair(p);  // boot_id mặc định đọc từ /proc
    EXPECT_NO_THROW({ SeqpacketMaintenanceClient defaults(p[0]); });
    (void)::close(p[1]);
}

// ---------------------------------------------------------------- 2
TEST(Rl07RuntimeIpc, HeldImmediatelyThroughOtaJobService) {
    Harness h([](const json& request, int) { return with_state(request, "held"); });
    h.to_preflight("job-1");
    const auto r = h.trigger("job-1", 800);
    EXPECT_EQ(r.status, 200) << r.reason;
    EXPECT_TRUE(r.accepted);
    EXPECT_EQ(r.reason, "maintenance_granted");
    EXPECT_EQ(r.snapshot.stage, JobStage::installing);
    EXPECT_EQ(h.runtime->requests(), 1);
    EXPECT_TRUE(h.runtime->protocol_ok());
    const auto seen = h.runtime->seen();
    ASSERT_EQ(seen.size(), 1U);
    EXPECT_EQ(seen[0]["job"], normalize_maintenance_token(maintenance_job_domain, "job-1"));
    EXPECT_EQ(seen[0]["operation"], normalize_maintenance_token(maintenance_operation_domain, "op-job-1"));
    EXPECT_EQ(seen[0]["boot"], boot_hex);
    h.open();  // mô phỏng reboot: mở lại từ đĩa
    EXPECT_EQ(h.svc->current_job().stage, JobStage::installing);
    EXPECT_EQ(h.client->release_count(), 0U);
}

// ---------------------------------------------------------------- 3
TEST(Rl07RuntimeIpc, PendingDrainThenHeldAndTimeout) {
    {
        Harness h([](const json& request, int index) { return with_state(request, index <= 3 ? "pending" : "held"); });
        h.to_preflight("job-1");
        const auto r = h.trigger("job-1", 900);
        EXPECT_EQ(r.status, 200) << r.reason << " " << r.snapshot.error_detail;
        EXPECT_EQ(r.snapshot.stage, JobStage::installing);
        EXPECT_EQ(h.runtime->requests(), 4);
        EXPECT_TRUE(h.runtime->protocol_ok());
        const auto seen = h.runtime->seen();
        for (const auto& request : seen) { EXPECT_EQ(request, seen.front()) << "same tuple polled every time"; }
    }
    {
        Harness h([](const json& request, int) { return with_state(request, "pending"); });
        h.to_preflight("job-1");
        const auto r = h.trigger("job-1", 300);
        expect_fail_closed(h, r, "maintenance_timed_out", "runtime_drain_timed_out");
        EXPECT_GE(h.runtime->requests(), 3);
        h.open();
        EXPECT_EQ(h.svc->current_job().stage, JobStage::deferred);
    }
    {
        Harness h([](const json& request, int) { return with_state(request, "held"); });
        h.to_preflight("job-1");
        const auto r = h.svc->trigger_maintenance("job-1", steady_ms() - 5, steady_ms());
        expect_fail_closed(h, r, "maintenance_timed_out", "deadline_already_passed");
        EXPECT_EQ(h.runtime->requests(), 0) << "an expired deadline never reaches the Runtime";
    }
}

// ---------------------------------------------------------------- 4
TEST(Rl07RuntimeIpc, DeniedExpiredAndPeerDisconnectFailClosed) {
    {
        Harness h([](const json& request, int) { return with_state(request, "denied"); });
        h.to_preflight("job-1");
        expect_fail_closed(h, h.trigger("job-1", 500), "deferred_unsafe_state", "runtime_hold_denied");
    }
    {
        Harness h([](const json& request, int) { return with_state(request, "expired"); });
        h.to_preflight("job-1");
        expect_fail_closed(h, h.trigger("job-1", 500), "maintenance_timed_out", "runtime_hold_expired");
    }
    {
        Harness h([](const json&, int) { return std::optional<std::string>{}; });  // đóng socket sau gói đầu
        h.to_preflight("job-1");
        const auto r = h.trigger("job-1", 500);
        EXPECT_EQ(r.status, 409);
        EXPECT_EQ(r.snapshot.stage, JobStage::deferred);
        EXPECT_EQ(r.snapshot.error_code, "deferred_unsafe_state");
        EXPECT_TRUE(r.snapshot.error_detail == "ipc_recv_invalid" || r.snapshot.error_detail == "ipc_peer_closed" ||
            r.snapshot.error_detail == "ipc_send_failed") << r.snapshot.error_detail;
        // Lần thử lại trên kênh đã đóng vẫn fail-closed, không bao giờ vào installing.
        const auto again = h.trigger("job-1", 500);
        EXPECT_EQ(again.status, 409);
        EXPECT_EQ(again.snapshot.stage, JobStage::deferred);
    }
    {
        Harness h([](const json& request, int) { return with_state(request, "held"); });
        h.to_preflight("job-1");
        h.runtime.reset();  // Runtime biến mất trước khi gửi
        const auto r = h.trigger("job-1", 500);
        EXPECT_EQ(r.status, 409);
        EXPECT_EQ(r.snapshot.error_code, "deferred_unsafe_state");
        EXPECT_NE(h.svc->current_job().stage, JobStage::installing);
    }
    {
        Harness h([](const json&, int) { return std::optional<std::string>{}; });
        h.runtime.reset();  // peer đóng và không ai trả lời: không được treo
        h.to_preflight("job-1");
        const auto start = steady_ms();
        (void)h.trigger("job-1", 900);
        EXPECT_LT(steady_ms() - start, 1500);
    }
}

// ---------------------------------------------------------------- 5
TEST(Rl07RuntimeIpc, TamperedOrMismatchedEchoRejectedFailClosed) {
    struct Case {
        const char* name;
        std::function<std::string(json)> make;
        const char* detail;
    };
    const std::vector<Case> cases = {
        {"boot", [](json r) { r["boot"] = std::string(32, 'b'); r["state"] = "held"; return r.dump(); }, "runtime_reply_mismatch"},
        {"job", [](json r) { r["job"] = std::string(32, 'c'); r["state"] = "held"; return r.dump(); }, "runtime_reply_mismatch"},
        {"operation", [](json r) { r["operation"] = std::string(32, 'd'); r["state"] = "held"; return r.dump(); }, "runtime_reply_mismatch"},
        {"deadline", [](json r) { r["deadline_ms"] = r["deadline_ms"].get<std::int64_t>() + 1; r["state"] = "held"; return r.dump(); },
            "runtime_reply_mismatch"},
        {"op", [](json r) { r["op"] = "release"; r["state"] = "held"; return r.dump(); }, "runtime_reply_mismatch"},
        {"extra_field", [](json r) { r["state"] = "held"; r["extra"] = 1; return r.dump(); }, "runtime_reply_mismatch"},
        {"missing_field", [](json r) { r["state"] = "held"; r.erase("op"); return r.dump(); }, "runtime_reply_mismatch"},
        {"no_state", [](json r) { return r.dump(); }, "runtime_reply_mismatch"},
        {"state_not_string", [](json r) { r["state"] = 1; return r.dump(); }, "runtime_reply_mismatch"},
        {"garbage", [](json) { return std::string("not json at all {{{"); }, "runtime_reply_mismatch"},
        {"json_array", [](json) { return std::string("[1,2,3]"); }, "runtime_reply_mismatch"},
        {"oversize", [](json r) { r["state"] = std::string(600, 'x'); return r.dump(); }, "ipc_recv_invalid"},
        {"unknown_state", [](json r) { r["state"] = "weird"; return r.dump(); }, "runtime_reply_unknown_state"},
        {"held_uppercase", [](json r) { r["state"] = "HELD"; return r.dump(); }, "runtime_reply_unknown_state"},
    };
    for (const auto& c : cases) {
        Harness h([&c](const json& request, int) { return c.make(request); });
        h.to_preflight("job-1");
        const auto r = h.trigger("job-1", 500);
        SCOPED_TRACE(c.name);
        expect_fail_closed(h, r, "deferred_unsafe_state", c.detail);
        EXPECT_EQ(h.runtime->requests(), 1);
    }
}

// ---------------------------------------------------------------- 6
TEST(Rl07RuntimeIpc, CancelAfterDeferredCallsReleaseHold) {
    Harness h([](const json& request, int) { return with_state(request, "denied"); });
    h.to_preflight("job-1");
    expect_fail_closed(h, h.trigger("job-1", 500), "deferred_unsafe_state", "runtime_hold_denied");
    EXPECT_EQ(h.client->release_count(), 0U);
    const auto c = h.svc->cancel_job("job-1", "operator", steady_ms());
    EXPECT_EQ(c.status, 200);
    EXPECT_EQ(c.snapshot.stage, JobStage::cancelled);
    EXPECT_EQ(h.client->release_count(), 1U);
    EXPECT_EQ(h.client->last_released_operation(), "op-job-1");
    EXPECT_EQ(h.runtime->requests(), 1) << "release_hold must not send anything on the v1 wire";
    h.open();
    EXPECT_EQ(h.svc->current_job().stage, JobStage::cancelled);
    EXPECT_EQ(h.svc->get_job("job-1").snapshot.stage, JobStage::cancelled);
}

// ---------------------------------------------------------------- 7
TEST(Rl07RuntimeIpc, ConcurrentStatusReadDuringSeqpacketDrainTSan) {
    const auto first = std::make_shared<std::atomic<std::int64_t>>(0);
    Harness h([first](const json& request, int) {
        std::int64_t zero = 0;
        first->compare_exchange_strong(zero, steady_ms());
        return with_state(request, steady_ms() - first->load() >= 150 ? "held" : "pending");
    });
    h.to_preflight("job-1");
    std::atomic<bool> stop{false}, saw_waiting{false};
    std::atomic<long> reads{0};
    std::atomic<std::int64_t> slowest_ms{0};
    auto reader = [&] {
        while (!stop.load()) {
            const auto start = steady_ms();
            const auto cur = h.svc->current_job();
            const auto got = h.svc->get_job("job-1");
            const auto text = h.svc->format_status_json();
            const auto took = steady_ms() - start;
            auto prev = slowest_ms.load();
            while (took > prev && !slowest_ms.compare_exchange_weak(prev, took)) {}
            if (cur.stage == JobStage::waiting_maintenance && got.snapshot.stage == JobStage::waiting_maintenance) { saw_waiting = true; }
            if (text.empty() || !json::accept(text)) { ADD_FAILURE() << "status json invalid"; }
            ++reads;
        }
    };
    std::thread r1(reader), r2(reader);
    JobApiResponse result;
    std::thread owner([&] { result = h.trigger("job-1", 900); });
    owner.join();
    stop = true;
    r1.join();
    r2.join();
    EXPECT_EQ(result.status, 200) << result.reason << " " << result.snapshot.error_detail;
    EXPECT_EQ(result.snapshot.stage, JobStage::installing);
    EXPECT_TRUE(saw_waiting.load()) << "readers observed the persisted waiting_maintenance stage during the drain";
    EXPECT_GT(reads.load(), 0);
    EXPECT_LT(slowest_ms.load(), 100) << "readers are never blocked by the socket drain";
    EXPECT_GE(h.runtime->requests(), 4);
}
}  // namespace
}  // namespace sbk::edge::update
