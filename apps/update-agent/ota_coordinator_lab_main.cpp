// RL07 / Chặng 4C (Hướng B1): sbk-edge-ota-coordinator-lab.
//
// Tiến trình phát triển (chỉ build ở biến thể `development`) nối thật OtaJobService (LinuxDurableFiles),
// SeqpacketMaintenanceClient (AF_UNIX/SOCK_SEQPACKET thừa kế từ tiến trình cha), ConfirmationOwner + TrialJournal +
// development::FileTrialBackend (LinuxDurableFiles) và điều phối bằng OtaUpdateCoordinator qua giao thức NDJSON
// stdin/stdout. FileTrialBackend là MÔ HÌNH FILE MARKER cho lab; đây KHÔNG phải daemon production và KHÔNG phải boot
// A/B thật (RAUC/bootloader). Không in đường dẫn đĩa, token hay secret ra stdout/stderr.
#include "lab_clock.hpp"

#include <sbk_edge/platform/linux/durable_files.hpp>
#include <sbk_edge/update/confirmation_owner.hpp>
#include <sbk_edge/update/development/file_backend.hpp>
#include <sbk_edge/update/ota_update_coordinator.hpp>
#include <sbk_edge/update/runtime_maintenance_client.hpp>
#include <sbk_edge/update/trial_journal.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <sys/random.h>
#include <unistd.h>
#include <utility>
#include <vector>

namespace {
using namespace sbk::edge;
using namespace sbk::edge::update;
using namespace sbk::edge::update::development;
using Json = nlohmann::json;

constexpr std::size_t max_line_bytes = 16384;
constexpr std::size_t max_text_bytes = 1024;
constexpr int exit_usage = 2, exit_job_store = 3, exit_trial = 4, exit_output = 5;

struct BadRequest final : std::exception {
    const char* what() const noexcept override { return "bad_request"; }
};
[[noreturn]] void bad() { throw BadRequest{}; }

class LinuxClock final : public UpdateClock {
public:
    std::optional<ClockPair> now() const noexcept override {
        return sample_lab_clock([](clockid_t id, timespec* value) noexcept { return ::clock_gettime(id, value); });
    }
};

class Ids final : public UpdateOperationIds {
public:
    std::optional<Identity> next(const UpdateWindow& window) override {
        Identity out{};
        std::size_t filled = 0;
        for (unsigned calls = 0; calls < 32 && filled < out.size(); ++calls) {
            if (!window.live()) { return {}; }
            const auto n = ::getrandom(out.data() + filled, out.size() - filled, GRND_NONBLOCK);
            if (n < 0) {
                if (errno == EINTR) { continue; }
                return {};
            }
            if (n == 0) { return {}; }
            filled += static_cast<std::size_t>(n);
        }
        return filled == out.size() && out != Identity{} && window.live() ? std::optional{out} : std::nullopt;
    }
};

// Đọc yêu cầu JSON chặt: khóa lạ, sai kiểu, thiếu khóa hay chuỗi quá dài đều là bad_request.
class Req {
public:
    explicit Req(const Json& value, bool top_level = false) : j_(value) {
        if (!j_.is_object()) { bad(); }
        if (top_level) { used_.insert("op"); }
    }
    std::string str(const char* key, bool allow_empty = false) {
        const auto& v = field(key);
        if (!v.is_string()) { bad(); }
        auto s = v.get<std::string>();
        if (s.size() > max_text_bytes || (!allow_empty && s.empty())) { bad(); }
        return s;
    }
    std::optional<std::string> str_opt(const char* key) {
        if (!j_.contains(key)) { return std::nullopt; }
        return str(key, true);
    }
    std::int64_t i64(const char* key) {
        const auto& v = field(key);
        if (!v.is_number_integer()) { bad(); }
        if (v.is_number_unsigned() && v.get<std::uint64_t>() > static_cast<std::uint64_t>(INT64_MAX / 4)) { bad(); }
        const auto n = v.get<std::int64_t>();
        if (n < 0 || n > INT64_MAX / 4) { bad(); }
        return n;
    }
    std::uint64_t u64(const char* key) {
        const auto& v = field(key);
        if (!v.is_number_unsigned()) { bad(); }
        return v.get<std::uint64_t>();
    }
    std::optional<std::uint32_t> u32_opt(const char* key, std::uint32_t high) {
        if (!j_.contains(key)) { return std::nullopt; }
        const auto n = u64(key);
        if (n > high) { bad(); }
        return static_cast<std::uint32_t>(n);
    }
    bool boolean(const char* key) {
        const auto& v = field(key);
        if (!v.is_boolean()) { bad(); }
        return v.get<bool>();
    }
    std::optional<bool> boolean_opt(const char* key) {
        if (!j_.contains(key)) { return std::nullopt; }
        return boolean(key);
    }
    const Json& object(const char* key) {
        const auto& v = field(key);
        if (!v.is_object()) { bad(); }
        return v;
    }
    [[nodiscard]] bool has(const char* key) const { return j_.contains(key); }
    void finish() const {
        if (j_.size() != used_.size()) { bad(); }
    }

private:
    const Json& field(const char* key) {
        const auto found = j_.find(key);
        if (found == j_.end()) { bad(); }
        used_.insert(key);
        return *found;
    }
    const Json& j_;
    std::set<std::string> used_;
};

// Đọc từng dòng stdin có trần kích thước. Dòng vượt trần bị bỏ tới ký tự xuống dòng kế tiếp.
class LineReader {
public:
    enum class Result { line, oversize, eof };
    Result next(std::string& out) {
        for (;;) {
            const auto pos = buf_.find('\n');
            if (pos != std::string::npos) {
                const bool too_long = overflow_ || pos > max_line_bytes;
                std::string taken = buf_.substr(0, pos);
                buf_.erase(0, pos + 1);
                overflow_ = false;
                if (too_long) { return Result::oversize; }
                if (!taken.empty() && taken.back() == '\r') { taken.pop_back(); }
                out = std::move(taken);
                return Result::line;
            }
            if (buf_.size() > max_line_bytes) {
                overflow_ = true;
                buf_.clear();
            }
            std::array<char, 4096> chunk{};
            const auto n = ::read(STDIN_FILENO, chunk.data(), chunk.size());
            if (n < 0) {
                if (errno == EINTR) { continue; }
                return Result::eof;
            }
            if (n == 0) { return Result::eof; }
            buf_.append(chunk.data(), static_cast<std::size_t>(n));
        }
    }

private:
    std::string buf_;
    bool overflow_{false};
};

bool write_line(const Json& value) {
    const auto text = value.dump(-1, ' ', false, Json::error_handler_t::replace) + "\n";
    std::size_t done = 0;
    while (done < text.size()) {
        const auto n = ::write(STDOUT_FILENO, text.data() + done, text.size() - done);
        if (n < 0) {
            if (errno == EINTR) { continue; }
            return false;
        }
        done += static_cast<std::size_t>(n);
    }
    return true;
}

Json error_json(int status, const char* error) { return {{"ok", false}, {"status", status}, {"error", error}}; }

Json slots_json(const OtaSlotState& s) {
    return {{"active_slot", s.active_slot}, {"inactive_slot", s.inactive_slot}, {"last_good_slot", s.last_good_slot},
        {"current_version", s.current_version}, {"last_good_version", s.last_good_version}};
}
Json job_json(const OtaJobSnapshot& s) {
    return {{"stage", to_string(s.stage)}, {"job_id", s.job_id}, {"release_id", s.release_id}, {"target_version", s.target_version},
        {"target_slot", s.target_slot}, {"active_slot", s.active_slot}, {"last_good_slot", s.last_good_slot},
        {"progress_percent", s.progress_percent}, {"boot_attempts_used", s.boot_attempts_used},
        {"max_boot_attempts", s.max_boot_attempts}, {"error_code", s.error_code}, {"revision", s.revision}};
}
Json api_json(const JobApiResponse& r) {
    return {{"ok", r.status >= 200 && r.status < 300}, {"status", r.status}, {"accepted", r.accepted},
        {"idempotent_replay", r.idempotent_replay}, {"reason", r.reason}, {"stage", to_string(r.snapshot.stage)},
        {"job", job_json(r.snapshot)}, {"slots", slots_json(r.slots)}};
}
const char* phase_name(ConfirmationPhase p) {
    switch (p) {
    case ConfirmationPhase::idle: return "idle";
    case ConfirmationPhase::waiting_health: return "waiting_health";
    case ConfirmationPhase::waiting_backend: return "waiting_backend";
    case ConfirmationPhase::confirmed: return "confirmed";
    case ConfirmationPhase::rollback_requested: return "rollback_requested";
    case ConfirmationPhase::rolled_back: return "rolled_back";
    case ConfirmationPhase::needs_reconcile: return "needs_reconcile";
    case ConfirmationPhase::cancelled: return "cancelled";
    case ConfirmationPhase::not_applied: return "not_applied";
    }
    return "unknown";
}
Json action_json(const CoordinatorActionResult& r) {
    const auto& job = r.job_response;
    Json out{{"ok", job.status >= 200 && job.status < 300}, {"status", job.status}, {"accepted", job.accepted},
        {"reason", job.reason}, {"stage", to_string(job.snapshot.stage)}, {"coordinator_detail", r.coordinator_detail},
        {"backend_confirmed", r.backend_confirmed}, {"backend_rolled_back", r.backend_rolled_back},
        {"confirmation_phase", nullptr}, {"slots", slots_json(job.slots)}, {"current_job", job_json(job.snapshot)}};
    if (r.confirmation) {
        out["confirmation_phase"] = static_cast<int>(r.confirmation->phase);
        out["confirmation_phase_name"] = phase_name(r.confirmation->phase);
        out["confirmation_reason"] = static_cast<int>(r.confirmation->reason);
    }
    return out;
}

TrialHealthGateInput parse_gate(Req& req) {
    Req g(req.object("gate"));
    TrialHealthGateInput in;
    in.data_writable = g.boolean("data_writable");
    in.hardware_resolved = g.boolean("hardware_resolved");
    in.config_schema_valid = g.boolean("config_schema_valid");
    in.services_ipc_ready = g.boolean("services_ipc_ready");
    in.runtime_heartbeat_ok = g.boolean("runtime_heartbeat_ok");
    in.required_bus_ok = g.boolean("required_bus_ok");
    in.binding_matches_job = g.boolean("binding_matches_job");
    in.stable_window_elapsed = g.boolean("stable_window_elapsed");
    in.field_devices_offline = g.boolean_opt("field_devices_offline").value_or(false);
    in.wan_or_vpn_offline = g.boolean_opt("wan_or_vpn_offline").value_or(false);
    in.health_deadline_exceeded = g.boolean_opt("health_deadline_exceeded").value_or(false);
    in.required_capability_missing = g.boolean_opt("required_capability_missing").value_or(false);
    g.finish();
    return in;
}

std::unique_ptr<platform::DurableFiles> open_files(const char* root) {
    auto value = platform::linux::open_durable_files(root);
    if (!value.ok()) { return nullptr; }
    return std::move(value.files);
}

// Pha boot trial (tùy chọn). "Boot" của lab là boot ảo lấy từ admission.json; sau complete_lab_rollback context là
// slot dự phòng với boot khác (mô phỏng slot A đã boot). Tiến trình resume thử context chính trước, rồi mới thử slot
// dự phòng; nếu cả hai đều không khớp marker trên đĩa thì fail-closed.
class Trial {
public:
    Trial(std::unique_ptr<platform::DurableFiles> control, std::unique_ptr<platform::DurableFiles> journal_files,
        std::unique_ptr<platform::DurableFiles> backend_files, const LinuxClock& clock, Ids& ids)
        : clock_(clock), admitted_(load_admission(*control)),
          backend_(std::move(backend_files), admitted_, [this] { return context(); }),
          journal_(std::move(journal_files)), owner_(journal_, backend_, clock, ids) {}

    bool start(bool enroll) {
        if (enroll) {
            if (!backend_.open(window(), true)) {
                std::fputs("ota-coordinator-lab: backend provisioning refused\n", stderr);
                return false;
            }
            const auto report = owner_.enroll(true);
            if (report.phase != ConfirmationPhase::waiting_health) {
                std::fprintf(stderr, "ota-coordinator-lab: enroll phase=%d reason=%d journal=%d\n", static_cast<int>(report.phase),
                    static_cast<int>(report.reason), static_cast<int>(report.journal_outcome));
                return false;
            }
            return true;
        }
        if (!backend_.open(window(), false)) { return false; }
        // open() chỉ đọc marker; context (boot ảo + service) mới quyết định backend có "admitted" hay không. Marker
        // rolled_back chỉ khớp context slot dự phòng, nên thử context chính trước rồi mới thử slot dự phòng.
        if (!backend_.inspect(window()).admitted && admitted_.fallback) {
            fallback_mode_ = true;
            if (!backend_.inspect(window()).admitted) { fallback_mode_ = false; }
        }
        (void)owner_.resume();
        return true;
    }

    [[nodiscard]] ConfirmationOwner& owner() { return owner_; }
    [[nodiscard]] const LabAdmission& admission() const { return admitted_; }

    std::optional<TrialHealthProof> make_proof(Req& proof_req) {
        const auto now = clock_.now();
        if (!now) { return std::nullopt; }
        const bool healthy = proof_req.boolean_opt("healthy").value_or(true);
        const auto flag = [&](const char* key) { return proof_req.boolean_opt(key).value_or(healthy); };
        TrialHealthProof proof;
        proof.binding = admitted_.binding;
        proof.reporter.fill(0x52);
        proof.graph.fill(0x47);
        proof.sequence = std::max<std::uint64_t>(sequence_ + 1, static_cast<std::uint64_t>(now->monotonic_ms));
        sequence_ = proof.sequence;
        proof.sampled_ms = now->monotonic_ms;
        proof.services_healthy = flag("services_healthy");
        proof.config_current = flag("config_current");
        proof.io_progress = flag("io_progress");
        proof.storage_healthy = flag("storage_healthy");
        proof.time_valid = proof_req.boolean_opt("time_trusted").value_or(true);
        proof_req.finish();
        return proof;
    }

    BackendAction complete_rollback() {
        if (!admitted_.fallback) { return BackendAction::rejected; }
        const bool before = fallback_mode_;
        fallback_mode_ = true;
        const auto result = backend_.complete_rollback(window());
        if (result != BackendAction::accepted) { fallback_mode_ = before; }
        return result;
    }

private:
    static LabAdmission load_admission(platform::DurableFiles& control) {
        const auto bytes = control.read("admission.json", 4096);
        if (!bytes.ok()) { throw std::runtime_error("admission"); }
        return decode_lab_admission(bytes.bytes);
    }
    std::optional<LabPlatformContext> context() const {
        const ServiceContext primary{admitted_.binding.hardware, admitted_.binding.config, admitted_.binding.data};
        if (!fallback_mode_) { return LabPlatformContext{admitted_.binding.boot, primary}; }
        if (!admitted_.fallback) { return std::nullopt; }
        Identity boot = admitted_.binding.boot;
        boot[0] = static_cast<std::uint8_t>(boot[0] ^ 0xFFU);
        if (boot == Identity{}) { boot[15] = 1; }
        return LabPlatformContext{boot, *admitted_.fallback};
    }
    UpdateWindow window() const {
        const auto now = clock_.now();
        if (!now) { throw std::runtime_error("clock"); }
        return UpdateWindow{clock_, *now, now->monotonic_ms + 500, admitted_.policy.suspend_ms, {}};
    }

    const LinuxClock& clock_;
    LabAdmission admitted_;
    bool fallback_mode_{false};
    std::uint64_t sequence_{0};
    FileTrialBackend backend_;
    TrialJournal journal_;
    ConfirmationOwner owner_;
};

struct Options {
    std::string job_store;
    OtaSlotState slots;
    std::optional<int> maintenance_fd;
    std::string boot_id;
    std::vector<std::string> trial_dirs;
    bool enroll{false};
};

std::optional<std::string> next_arg(int argc, char** argv, int& i) {
    if (i + 1 >= argc) { return std::nullopt; }
    return std::string(argv[++i]);
}
bool lower_hex32(std::string_view s) {
    return s.size() == 32 && std::all_of(s.begin(), s.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}
std::optional<OtaSlotState> parse_slots(std::string_view text) {
    std::vector<std::string> parts;
    std::size_t start = 0;
    for (;;) {
        const auto colon = text.find(':', start);
        if (colon == std::string_view::npos) {
            parts.emplace_back(text.substr(start));
            break;
        }
        parts.emplace_back(text.substr(start, colon - start));
        start = colon + 1;
    }
    if (parts.size() != 5 || std::any_of(parts.begin(), parts.end(), [](const auto& p) { return p.empty() || p.size() > 64; })) {
        return std::nullopt;
    }
    return OtaSlotState{parts[0], parts[1], parts[2], parts[3], parts[4]};
}
std::optional<Options> parse_options(int argc, char** argv) {
    Options o;
    bool have_store = false, have_slots = false;
    for (int i = 1; i < argc; ++i) {
        const std::string_view flag(argv[i]);
        if (flag == "--job-store" && !have_store) {
            const auto v = next_arg(argc, argv, i);
            if (!v || v->empty()) { return std::nullopt; }
            o.job_store = *v;
            have_store = true;
        } else if (flag == "--slots" && !have_slots) {
            const auto v = next_arg(argc, argv, i);
            const auto parsed = v ? parse_slots(*v) : std::nullopt;
            if (!parsed) { return std::nullopt; }
            o.slots = *parsed;
            have_slots = true;
        } else if (flag == "--maintenance-fd" && !o.maintenance_fd) {
            const auto v = next_arg(argc, argv, i);
            int fd = -1;
            if (!v) { return std::nullopt; }
            const auto r = std::from_chars(v->data(), v->data() + v->size(), fd);
            if (r.ec != std::errc{} || r.ptr != v->data() + v->size() || fd < 0) { return std::nullopt; }
            o.maintenance_fd = fd;
        } else if (flag == "--boot-id" && o.boot_id.empty()) {
            const auto v = next_arg(argc, argv, i);
            if (!v || !lower_hex32(*v)) { return std::nullopt; }
            o.boot_id = *v;
        } else if (flag == "--trial-dirs" && o.trial_dirs.empty()) {
            for (int k = 0; k < 3; ++k) {
                const auto v = next_arg(argc, argv, i);
                if (!v || v->empty()) { return std::nullopt; }
                o.trial_dirs.push_back(*v);
            }
        } else if (flag == "--enroll" && !o.enroll) {
            o.enroll = true;
        } else {
            return std::nullopt;
        }
    }
    if (!have_store || !have_slots || (o.enroll && o.trial_dirs.empty())) { return std::nullopt; }
    return o;
}

JobSource parse_source(const std::optional<std::string>& s) {
    if (!s || *s == "web") { return JobSource::web; }
    if (*s == "mqtt") { return JobSource::mqtt; }
    if (*s == "cloud") { return JobSource::cloud; }
    bad();
}

struct Lab {
    OtaUpdateCoordinator& coordinator;
    OtaJobService& jobs;
    Trial* trial;
    bool has_maintenance;
};

Json handle_status(Lab& lab, Req& req) {
    req.finish();
    const auto snap = lab.coordinator.snapshot();
    Json out{{"ok", true}, {"status", Json::parse(lab.coordinator.format_status_json())}, {"confirmation_phase", nullptr},
        {"confirmation_reason", nullptr}};
    if (snap.confirmation_phase) { out["confirmation_phase"] = static_cast<int>(*snap.confirmation_phase); }
    if (snap.confirmation_reason) { out["confirmation_reason"] = static_cast<int>(*snap.confirmation_reason); }
    return out;
}

Json handle_reconcile(Lab& lab, Req& req, bool rollback_only) {
    const auto job_id = req.str("job_id");
    const auto now_ms = req.i64("now_ms");
    if (rollback_only) {
        req.finish();
        return action_json(lab.coordinator.request_trial_rollback(job_id, now_ms));
    }
    const auto gate = parse_gate(req);
    std::optional<TrialHealthProof> proof;
    if (req.has("proof")) {
        if (lab.trial == nullptr) { bad(); }
        Req p(req.object("proof"));
        proof = lab.trial->make_proof(p);
        if (!proof) { return error_json(503, "clock_unavailable"); }
    }
    req.finish();
    return action_json(lab.coordinator.reconcile_boot_trial(job_id, proof ? &*proof : nullptr, gate, now_ms));
}

Json dispatch(Lab& lab, const Json& request) {
    Req req(request, true);
    const auto op = request.contains("op") && request["op"].is_string() ? request["op"].get<std::string>() : std::string();
    auto& c = lab.coordinator;
    if (op == "status") { return handle_status(lab, req); }
    if (op == "submit_job") {
        OtaJobOffer offer;
        offer.job_id = req.str("job_id");
        offer.idempotency_key = req.str("idempotency_key");
        offer.release_id = req.str("release_id");
        offer.target_version = req.str("target_version");
        offer.artifact_sha256 = req.str("artifact_sha256");
        offer.artifact_bytes = req.u64("artifact_bytes");
        offer.source = parse_source(req.str_opt("source"));
        offer.max_boot_attempts = req.u32_opt("max_boot_attempts", 100).value_or(3);
        const auto now = req.i64("now_ms");
        req.finish();
        return api_json(c.submit_job(offer, now));
    }
    if (op == "begin_download") {
        const auto id = req.str("job_id");
        const auto now = req.i64("now_ms");
        req.finish();
        return api_json(c.begin_download(id, now));
    }
    if (op == "update_download_progress") {
        const auto id = req.str("job_id");
        const auto bytes = req.u64("bytes_received");
        const auto now = req.i64("now_ms");
        req.finish();
        return api_json(c.update_download_progress(id, bytes, now));
    }
    if (op == "complete_download_and_verify") {
        const auto id = req.str("job_id");
        const auto sha = req.str("verified_sha256");
        const auto bytes = req.u64("verified_bytes");
        const auto signature = req.boolean("signature_valid");
        const auto now = req.i64("now_ms");
        req.finish();
        return api_json(c.complete_download_and_verify(id, sha, bytes, signature, now));
    }
    if (op == "fail_download") {
        const auto id = req.str("job_id");
        const auto code = req.str("error_code");
        const auto detail = req.str("detail", true);
        const auto now = req.i64("now_ms");
        req.finish();
        return api_json(c.fail_download(id, code, detail, now));
    }
    if (op == "record_preflight") {
        const auto id = req.str("job_id");
        PreflightVerdict v;
        v.board_compatible = req.boolean("board_compatible");
        v.storage_ok = req.boolean("storage_ok");
        v.bootloader_ready = req.boolean("bootloader_ready");
        v.schema_compatible = req.boolean("schema_compatible");
        v.credential_ok = req.boolean("credential_ok");
        v.version_allowed = req.boolean("version_allowed");
        v.detail = req.str_opt("detail").value_or("");
        const auto now = req.i64("now_ms");
        req.finish();
        return api_json(c.record_preflight(id, v, now));
    }
    if (op == "trigger_maintenance") {
        const auto id = req.str("job_id");
        const auto deadline = req.i64("deadline_ms");
        const auto now = req.i64("now_ms");
        req.finish();
        return api_json(c.trigger_maintenance(id, deadline, now));
    }
    if (op == "record_install_result") {
        const auto id = req.str("job_id");
        const auto success = req.boolean("success");
        const auto code = req.str_opt("error_code").value_or("");
        const auto detail = req.str_opt("detail").value_or("");
        const auto now = req.i64("now_ms");
        req.finish();
        return api_json(c.record_install_result(id, success, code, detail, now));
    }
    if (op == "enter_boot_trial") {
        const auto id = req.str("job_id");
        const auto slot = req.str("booted_slot");
        const auto version = req.str("booted_version");
        const auto now = req.i64("now_ms");
        req.finish();
        return api_json(c.enter_boot_trial(id, slot, version, now));
    }
    if (op == "reconcile_boot_trial") { return handle_reconcile(lab, req, false); }
    if (op == "request_trial_rollback") { return handle_reconcile(lab, req, true); }
    if (op == "complete_lab_rollback") {
        req.finish();
        if (lab.trial == nullptr) { return error_json(503, "trial_unavailable"); }
        const auto result = lab.trial->complete_rollback();
        const bool ok = result == BackendAction::accepted;
        return {{"ok", ok}, {"status", ok ? 200 : 409}, {"backend_rollback_completed", ok},
            {"reason", ok ? "rolled_back_receipt" : "rollback_not_completed"}};
    }
    if (op == "mark_reported") {
        const auto id = req.str("job_id");
        const auto now = req.i64("now_ms");
        req.finish();
        return api_json(c.mark_reported(id, now));
    }
    if (op == "cancel_job") {
        const auto id = req.str("job_id");
        const auto reason = req.str_opt("reason").value_or("operator_cancel");
        const auto now = req.i64("now_ms");
        req.finish();
        return api_json(c.cancel_job(id, reason, now));
    }
    if (op == "reset_to_idle") {
        req.finish();
        return api_json(c.reset_to_idle());
    }
    bad();
}

}  // namespace

int main(int argc, char** argv) {
    (void)std::signal(SIGPIPE, SIG_IGN);
    const auto options = parse_options(argc, argv);
    if (!options) {
        std::fputs("ota-coordinator-lab: invalid arguments\n", stderr);
        return exit_usage;
    }

    LinuxClock clock;
    Ids ids;
    std::unique_ptr<SeqpacketMaintenanceClient> maintenance;
    if (options->maintenance_fd) {
        try {
            SeqpacketMaintenanceOptions mo;
            mo.boot_id = options->boot_id;
            maintenance = std::make_unique<SeqpacketMaintenanceClient>(*options->maintenance_fd, mo);
        } catch (const std::exception&) {
            std::fputs("ota-coordinator-lab: maintenance channel rejected\n", stderr);
            return exit_usage;
        }
    }

    auto store = open_files(options->job_store.c_str());
    if (!store) {
        std::fputs("ota-coordinator-lab: job store unavailable\n", stderr);
        return exit_job_store;
    }
    auto opened = OtaJobService::open(std::move(store), options->slots, maintenance.get());
    if (!opened.ok()) {
        std::fprintf(stderr, "ota-coordinator-lab: job store open failed (%s)\n",
            opened.error == JobServiceOpenError::corrupt ? "corrupt"
            : opened.error == JobServiceOpenError::io ? "io" : "invalid_initial_slots");
        return exit_job_store;
    }
    auto& jobs = *opened.service;
    OtaUpdateCoordinator coordinator(jobs);

    std::unique_ptr<Trial> trial;
    if (!options->trial_dirs.empty()) {
        try {
            auto control = open_files(options->trial_dirs[0].c_str());
            auto journal = open_files(options->trial_dirs[1].c_str());
            auto backend = open_files(options->trial_dirs[2].c_str());
            if (!control || !journal || !backend) { throw std::runtime_error("trial_dirs"); }
            trial = std::make_unique<Trial>(std::move(control), std::move(journal), std::move(backend), clock, ids);
            if (!trial->start(options->enroll)) { throw std::runtime_error("trial_start"); }
        } catch (const std::exception& e) {
            // what() chỉ là token ngắn do lab/FileTrialBackend đặt, không chứa đường dẫn.
            std::fprintf(stderr, "ota-coordinator-lab: boot trial setup failed (%s)\n", e.what());
            coordinator.set_confirmation_owner(nullptr);
            return exit_trial;
        }
        coordinator.set_confirmation_owner(&trial->owner());
    }

    Lab lab{coordinator, jobs, trial.get(), maintenance != nullptr};
    int exit_code = 0;
    {
        Json ready{{"event", "ready"}, {"has_maintenance", maintenance != nullptr}, {"has_confirmation", trial != nullptr},
            {"development_file_backend", trial != nullptr}, {"status", Json::parse(coordinator.format_status_json())}};
        if (!write_line(ready)) { exit_code = exit_output; }
    }
    LineReader reader;
    std::string line;
    while (exit_code == 0) {
        const auto r = reader.next(line);
        if (r == LineReader::Result::eof) { break; }
        Json response;
        if (r == LineReader::Result::oversize) {
            response = error_json(400, "bad_request");
        } else {
            try {
                const auto parsed = Json::parse(line, nullptr, false);
                if (parsed.is_discarded() || !parsed.is_object() || !parsed.contains("op") || !parsed["op"].is_string()) { bad(); }
                if (parsed["op"].get<std::string>() == "quit") {
                    Req quit(parsed, true);
                    quit.finish();
                    if (!write_line({{"ok", true}, {"event", "bye"}})) { exit_code = exit_output; }
                    break;
                }
                response = dispatch(lab, parsed);
            } catch (const BadRequest&) {
                response = error_json(400, "bad_request");
            } catch (const std::exception&) {
                response = error_json(500, "internal_error");
            }
        }
        if (!write_line(response)) { exit_code = exit_output; }
    }
    coordinator.set_confirmation_owner(nullptr);
    return exit_code;
}
