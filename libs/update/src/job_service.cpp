#include <sbk_edge/update/job_service.hpp>

#include <openssl/evp.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <functional>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <utility>

namespace sbk::edge::update {
namespace {
using json = nlohmann::json;
using platform::FileError;

constexpr const char* state_file = "ota_job_state.json";
constexpr const char* tmp_prefix = "ota_job_state.json.tmp.";
constexpr std::size_t max_state_file_bytes = 1U << 20;
constexpr std::size_t max_list_entries = 256;

std::string sha256_hex(std::string_view data) {
    std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
    unsigned int length = 0;
    if (EVP_Digest(data.data(), data.size(), digest.data(), &length, EVP_sha256(), nullptr) != 1) { return {}; }
    static constexpr char hex[] = "0123456789abcdef";
    std::string out;
    for (unsigned int i = 0; i < length; ++i) {
        out.push_back(hex[digest[i] >> 4U]);
        out.push_back(hex[digest[i] & 0x0FU]);
    }
    return out;
}

bool contains_hostile(std::string_view v) {
    if (v.find("/dev/") != std::string_view::npos || v.find("..") != std::string_view::npos) { return true; }
    return std::any_of(v.begin(), v.end(), [](char c) {
        const auto u = static_cast<unsigned char>(c);
        return c == ';' || c == '|' || c == '&' || c == '$' || c == '`' || u < 0x20U || u == 0x7FU;
    });
}

json snapshot_json(const OtaJobSnapshot& s) {
    return {{"stage", to_string(s.stage)}, {"job_id", s.job_id}, {"idempotency_key", s.idempotency_key},
        {"source", to_string(s.source)}, {"release_id", s.release_id}, {"target_version", s.target_version},
        {"artifact_sha256", s.artifact_sha256}, {"artifact_bytes", s.artifact_bytes}, {"target_slot", s.target_slot},
        {"active_slot", s.active_slot}, {"last_good_slot", s.last_good_slot}, {"progress_percent", s.progress_percent},
        {"boot_attempts_used", s.boot_attempts_used}, {"max_boot_attempts", s.max_boot_attempts},
        {"error_code", s.error_code}, {"error_detail", s.error_detail}, {"revision", s.revision},
        {"stage_entered_at_ms", s.stage_entered_at_ms}};
}
std::optional<JobStage> parse_stage(const std::string& text) {
    for (int i = static_cast<int>(JobStage::idle); i <= static_cast<int>(JobStage::failed); ++i) {
        if (text == to_string(static_cast<JobStage>(i))) { return static_cast<JobStage>(i); }
    }
    return std::nullopt;
}
std::optional<JobSource> parse_source(const std::string& text) {
    for (const auto s : {JobSource::web, JobSource::mqtt, JobSource::cloud}) {
        if (text == to_string(s)) { return s; }
    }
    return std::nullopt;
}
std::optional<OtaJobSnapshot> snapshot_from_json(const json& j) {
    if (!j.is_object()) { return std::nullopt; }
    try {
        OtaJobSnapshot s;
        const auto stage = parse_stage(j.at("stage").get<std::string>());
        const auto source = parse_source(j.at("source").get<std::string>());
        if (!stage || !source) { return std::nullopt; }
        s.stage = *stage; s.source = *source;
        s.job_id = j.at("job_id").get<std::string>();
        s.idempotency_key = j.at("idempotency_key").get<std::string>();
        s.release_id = j.at("release_id").get<std::string>();
        s.target_version = j.at("target_version").get<std::string>();
        s.artifact_sha256 = j.at("artifact_sha256").get<std::string>();
        s.artifact_bytes = j.at("artifact_bytes").get<std::uint64_t>();
        s.target_slot = j.at("target_slot").get<std::string>();
        s.active_slot = j.at("active_slot").get<std::string>();
        s.last_good_slot = j.at("last_good_slot").get<std::string>();
        s.progress_percent = j.at("progress_percent").get<std::uint32_t>();
        s.boot_attempts_used = j.at("boot_attempts_used").get<std::uint32_t>();
        s.max_boot_attempts = j.at("max_boot_attempts").get<std::uint32_t>();
        s.error_code = j.at("error_code").get<std::string>();
        s.error_detail = j.at("error_detail").get<std::string>();
        s.revision = j.at("revision").get<std::uint64_t>();
        s.stage_entered_at_ms = j.at("stage_entered_at_ms").get<std::int64_t>();
        return s;
    } catch (const json::exception&) {
        return std::nullopt;
    }
}

int status_for_denied(std::string_view reason) {
    if (reason == "no_active_job" || reason == "job_id_mismatch") { return 404; }
    if (reason.starts_with("progress_")) { return 400; }
    if (reason.starts_with("invalid_") && reason != "invalid_stage_transition") { return 400; }
    return 409;
}

struct View {
    OtaJobSnapshot current;
    OtaSlotState slots;
    std::vector<OtaJobSnapshot> recent;
};
}  // namespace

struct OtaJobService::Impl {
    std::mutex op_mutex;            // tuần tự hóa mọi thay đổi (kể cả handshake chậm)
    mutable std::mutex view_mutex;  // chỉ bảo vệ view đã cache
    std::unique_ptr<platform::DurableFiles> store;
    MaintenanceHandshakeClient* maintenance{};
    JobServiceOptions options;
    std::optional<OtaStateMachine> machine;  // op_mutex
    std::vector<OtaJobSnapshot> history;     // op_mutex, mới nhất trước
    std::string last_bytes;                  // op_mutex, nội dung đã ghi bền gần nhất
    std::set<std::string> hold_jobs;         // op_mutex, job đã từng yêu cầu hold
    std::uint64_t file_seq{}, op_seq{};
    std::uint32_t last_persisted_progress{};  // op_mutex
    bool replaced_on_disk{};                  // op_mutex, đặt bởi persist()
    View view;                               // view_mutex

    std::optional<OtaStateMachine> clone(const OtaStateMachine& m) const {
        return OtaStateMachine::restore_from_state_json(m.export_state_json(), nullptr, options.max_artifact_bytes);
    }
    std::string encode(const OtaStateMachine& m, const std::vector<OtaJobSnapshot>& hist) const {
        const std::string machine_json = m.export_state_json();
        json h = json::array();
        for (const auto& s : hist) { h.push_back(snapshot_json(s)); }
        const std::string digest = sha256_hex(machine_json + "\n" + h.dump());
        return json{{"envelope_version", 1}, {"machine", machine_json}, {"history", h}, {"sha256", digest}}.dump();
    }
    FileError persist(const std::string& bytes) {
        const std::string tmp = tmp_prefix + std::to_string(++file_seq);
        if (const auto w = store->write_new(tmp, bytes); !w.ok()) {
            (void)store->remove_file(tmp);
            return w.error;
        }
        if (const auto r = store->replace_file(tmp, state_file); !r.ok()) {
            (void)store->remove_file(tmp);
            return r.error;
        }
        replaced_on_disk = true;
        return store->sync_directory("").error;
    }
    // sync_directory lỗi sau khi rename: đĩa có thể đã chạy trước RAM, nên cố ghi lại bản trước đó (best effort).
    void restore_previous() {
        const std::string tmp = tmp_prefix + std::to_string(++file_seq);
        if (!store->write_new(tmp, last_bytes).ok()) { (void)store->remove_file(tmp); return; }
        if (!store->replace_file(tmp, state_file).ok()) { (void)store->remove_file(tmp); return; }
        (void)store->sync_directory("");
    }
    void refresh_view() {
        View v;
        v.current = machine->snapshot();
        v.slots = machine->slot_state();
        if (v.current.stage != JobStage::idle && is_terminal_stage(v.current.stage)) { v.recent.push_back(v.current); }
        for (const auto& s : history) { v.recent.push_back(s); }
        if (v.recent.size() > options.max_history_jobs) { v.recent.resize(options.max_history_jobs); }
        std::scoped_lock lock(view_mutex);
        view = std::move(v);
    }
    void archive(const OtaJobSnapshot& before, const OtaJobSnapshot& after, std::vector<OtaJobSnapshot>& hist) const {
        if (before.stage == JobStage::idle || !is_terminal_stage(before.stage) || before.job_id == after.job_id) { return; }
        std::erase_if(hist, [&](const OtaJobSnapshot& s) { return s.job_id == before.job_id; });
        hist.insert(hist.begin(), before);
        if (hist.size() > options.max_history_jobs) { hist.resize(options.max_history_jobs); }
    }
    JobApiResponse response(int status, bool accepted, bool replay, std::string reason, OtaJobSnapshot snap) const {
        JobApiResponse r;
        r.status = status; r.accepted = accepted; r.idempotent_replay = replay; r.reason = std::move(reason);
        r.snapshot = std::move(snap);
        r.slots = machine->slot_state();
        return r;
    }
    // Gọi khi đang giữ op_mutex. Chạy trên bản sao, ghi bền, rồi mới commit (persist-before-ack).
    JobApiResponse mutate(const std::function<TransitionResult(OtaStateMachine&)>& fn, int ok_status) {
        const auto before = machine->snapshot();
        auto candidate = clone(*machine);
        if (!candidate) { return response(500, false, false, "state_clone_failed", before); }
        const TransitionResult r = fn(*candidate);
        if (!r.accepted) { return response(status_for_denied(r.reason), false, false, r.reason, r.snapshot); }
        if (r.idempotent_replay) { return response(200, true, true, r.reason, r.snapshot); }
        auto hist = history;
        archive(before, r.snapshot, hist);
        const std::string bytes = encode(*candidate, hist);
        if (bytes != last_bytes) {
            replaced_on_disk = false;
            if (persist(bytes) != FileError::none) {
                if (replaced_on_disk) { restore_previous(); }
                return response(500, false, false, "persistence_failed", before);
            }
            last_bytes = bytes;
            last_persisted_progress = r.snapshot.progress_percent;
        }
        machine = std::move(candidate);
        history = std::move(hist);
        refresh_view();
        return response(ok_status, true, false, r.reason, r.snapshot);
    }
    void release_if_held(const OtaJobSnapshot& s, std::string_view reason) {
        if (maintenance == nullptr) { return; }
        const auto it = hold_jobs.find(s.job_id);
        if (it == hold_jobs.end()) { return; }
        maintenance->release_hold(s.job_id, "op-" + s.job_id, reason);
        hold_jobs.erase(it);
    }
    JobApiResponse mutate_and_release(const std::function<TransitionResult(OtaStateMachine&)>& fn, int ok_status) {
        auto r = mutate(fn, ok_status);
        if (r.accepted && !r.idempotent_replay && is_terminal_stage(r.snapshot.stage)) { release_if_held(r.snapshot, "job_terminal"); }
        return r;
    }
};

OtaJobService::OtaJobService(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
OtaJobService::~OtaJobService() = default;

JobServiceOpenResult OtaJobService::open(std::unique_ptr<platform::DurableFiles> store, OtaSlotState initial_slots,
    MaintenanceHandshakeClient* maintenance, JobServiceOptions options) {
    JobServiceOpenResult out;
    if (!store || options.max_history_jobs == 0 || options.max_artifact_bytes == 0) {
        out.error = JobServiceOpenError::io; out.detail = "store_or_options_invalid";
        return out;
    }
    auto impl = std::make_unique<Impl>();
    impl->store = std::move(store);
    impl->maintenance = maintenance;
    impl->options = options;

    // Dọn file tạm mồ côi của lần crash trước; không bao giờ đụng file state thật.
    const auto listing = impl->store->list("", max_list_entries);
    if (!listing.ok()) { out.error = JobServiceOpenError::io; out.detail = "list_failed"; return out; }
    for (const auto& e : listing.entries) {
        if (!e.directory && e.name.starts_with(tmp_prefix)) { (void)impl->store->remove_file(e.name); }
    }

    const auto read = impl->store->read(state_file, max_state_file_bytes);
    if (read.error == FileError::missing) {
        try {
            impl->machine.emplace(std::move(initial_slots), options.max_artifact_bytes);
        } catch (const std::invalid_argument&) {
            out.error = JobServiceOpenError::invalid_initial_slots; out.detail = "invalid_initial_slots";
            return out;
        }
        const std::string bytes = impl->encode(*impl->machine, impl->history);
        if (impl->persist(bytes) != FileError::none) {
            out.error = JobServiceOpenError::io; out.detail = "initial_persist_failed";
            return out;
        }
        impl->last_bytes = bytes;
    } else if (!read.ok()) {
        out.error = JobServiceOpenError::io; out.detail = "read_failed";
        return out;
    } else {
        auto corrupt = [&](const char* why) {
            out.error = JobServiceOpenError::corrupt; out.detail = why;
            return std::move(out);
        };
        json env;
        try {
            env = json::parse(read.bytes);
        } catch (const json::exception&) {
            return corrupt("envelope_malformed");
        }
        try {
            if (!env.is_object() || env.at("envelope_version").get<int>() != 1) { return corrupt("envelope_version_unsupported"); }
            const std::string machine_json = env.at("machine").get<std::string>();
            const json& h = env.at("history");
            if (!h.is_array()) { return corrupt("history_malformed"); }
            if (env.at("sha256").get<std::string>() != sha256_hex(machine_json + "\n" + h.dump())) { return corrupt("envelope_hash_mismatch"); }
            std::string err;
            auto restored = OtaStateMachine::restore_from_state_json(machine_json, &err, options.max_artifact_bytes);
            if (!restored) { return corrupt("state_invalid"); }
            for (const auto& item : h) {
                auto s = snapshot_from_json(item);
                if (!s || !is_terminal_stage(s->stage)) { return corrupt("history_entry_invalid"); }
                impl->history.push_back(std::move(*s));
            }
            if (impl->history.size() > options.max_history_jobs) { impl->history.resize(options.max_history_jobs); }
            impl->machine.emplace(std::move(*restored));
            impl->last_bytes = read.bytes;
            impl->last_persisted_progress = impl->machine->snapshot().progress_percent;
        } catch (const json::exception&) {
            return corrupt("envelope_malformed");
        }
    }
    impl->refresh_view();
    out.service.reset(new OtaJobService(std::move(impl)));
    return out;
}

JobApiResponse OtaJobService::submit_job(const OtaJobOffer& offer, std::int64_t now_ms) {
    std::scoped_lock lock(impl_->op_mutex);
    for (const auto* field : {&offer.job_id, &offer.idempotency_key, &offer.release_id, &offer.target_version}) {
        if (contains_hostile(*field)) { return impl_->response(400, false, false, "invalid_input_hostile", impl_->machine->snapshot()); }
    }
    return impl_->mutate([&](OtaStateMachine& m) { return m.offer_job(offer, now_ms); }, 201);
}
JobApiResponse OtaJobService::begin_download(std::string_view job_id, std::int64_t now_ms) {
    std::scoped_lock lock(impl_->op_mutex);
    return impl_->mutate([&](OtaStateMachine& m) { return m.begin_download(job_id, now_ms); }, 200);
}
JobApiResponse OtaJobService::update_download_progress(std::string_view job_id, std::uint64_t bytes_received, std::int64_t now_ms) {
    std::scoped_lock lock(impl_->op_mutex);
    auto& i = *impl_;
    const auto before = i.machine->snapshot();
    // Chỉ ghi đĩa khi vượt ngưỡng phần trăm; còn lại chỉ cập nhật RAM để không bào mòn eMMC.
    if (before.job_id == job_id && before.artifact_bytes != 0 && before.stage == JobStage::downloading) {
        const auto pct = std::min<std::uint64_t>(100, bytes_received * 100 / before.artifact_bytes);
        const std::uint32_t step = std::max<std::uint32_t>(1, i.options.progress_persist_step_percent);
        if (pct < 100 && pct < static_cast<std::uint64_t>(i.last_persisted_progress) + step) {
            const auto r = i.machine->update_download_progress(job_id, bytes_received, now_ms);
            if (!r.accepted) { return i.response(status_for_denied(r.reason), false, false, r.reason, r.snapshot); }
            i.refresh_view();
            return i.response(200, true, false, r.reason, r.snapshot);
        }
    }
    return i.mutate([&](OtaStateMachine& m) { return m.update_download_progress(job_id, bytes_received, now_ms); }, 200);
}
JobApiResponse OtaJobService::complete_download_and_verify(std::string_view job_id, std::string_view verified_sha256,
    std::uint64_t verified_bytes, bool signature_valid, std::int64_t now_ms) {
    std::scoped_lock lock(impl_->op_mutex);
    return impl_->mutate([&](OtaStateMachine& m) {
        return m.complete_download_and_verify(job_id, verified_sha256, verified_bytes, signature_valid, now_ms);
    }, 200);
}
JobApiResponse OtaJobService::fail_download(std::string_view job_id, std::string_view error_code, std::string_view detail, std::int64_t now_ms) {
    std::scoped_lock lock(impl_->op_mutex);
    return impl_->mutate_and_release([&](OtaStateMachine& m) { return m.fail_download(job_id, error_code, detail, now_ms); }, 200);
}
JobApiResponse OtaJobService::record_preflight(std::string_view job_id, const PreflightVerdict& v, std::int64_t now_ms) {
    std::scoped_lock lock(impl_->op_mutex);
    return impl_->mutate([&](OtaStateMachine& m) { return m.record_preflight(job_id, v, now_ms); }, 200);
}

JobApiResponse OtaJobService::trigger_maintenance(std::string_view job_id, std::int64_t deadline_ms, std::int64_t now_ms) {
    std::scoped_lock lock(impl_->op_mutex);
    auto& i = *impl_;
    if (i.maintenance == nullptr) {
        return i.response(503, false, false, "maintenance_client_unavailable", i.machine->snapshot());
    }
    // Ghi waiting_maintenance trước để stage sống sót nếu mất điện giữa handshake. Nếu stage đã là
    // waiting_maintenance (lần trước bị ngắt giữa chừng) thì chỉ cần làm lại handshake.
    auto waiting = i.response(200, true, false, "ok", i.machine->snapshot());
    if (waiting.snapshot.job_id != job_id || waiting.snapshot.stage != JobStage::waiting_maintenance) {
        waiting = i.mutate([&](OtaStateMachine& m) { return m.request_maintenance(job_id, now_ms); }, 200);
        if (!waiting.accepted) { return waiting; }
    }

    const std::string job(job_id);
    const std::string operation_id = "op-" + job;
    MaintenanceHoldRequest req;
    req.job_id = job; req.operation_id = operation_id; req.release_id = waiting.snapshot.release_id;
    req.target_slot = waiting.snapshot.target_slot; req.deadline_ms = deadline_ms; req.now_ms = now_ms;
    i.hold_jobs.insert(job);
    ++i.op_seq;
    // Không giữ view_mutex: các hàm đọc vẫn trả ngay trong lúc runtime xử lý.
    MaintenanceHandshakeOutcome out = i.maintenance->request_hold(req);
    if (out.decision == MaintenanceDecision::granted && !out.runtime_acknowledged) {
        out.decision = MaintenanceDecision::deferred_unsafe_state;
        out.detail = "runtime_ack_missing";
    }
    if (out.decision == MaintenanceDecision::granted) {
        auto granted = i.mutate([&](OtaStateMachine& m) {
            return m.record_maintenance_result(job_id, MaintenanceDecision::granted, out.detail, now_ms);
        }, 200);
        if (granted.accepted) { granted.reason = "maintenance_granted"; return granted; }
        i.maintenance->release_hold(job, operation_id, "persistence_failed");
        i.hold_jobs.erase(job);
        if (granted.status == 500) {
            // Cố đưa stage về deferred để không kẹt ở waiting_maintenance; thất bại thì RAM giữ nguyên bản đã ghi.
            (void)i.mutate([&](OtaStateMachine& m) {
                return m.record_maintenance_result(job_id, MaintenanceDecision::deferred_unsafe_state, "persistence_failed", now_ms);
            }, 200);
        }
        return granted;
    }
    auto deferred = i.mutate([&](OtaStateMachine& m) {
        return m.record_maintenance_result(job_id, out.decision, out.detail, now_ms);
    }, 200);
    if (!deferred.accepted) { return deferred; }
    deferred.status = 409; deferred.accepted = false; deferred.reason = "maintenance_deferred";
    return deferred;
}

JobApiResponse OtaJobService::record_install_result(std::string_view job_id, bool success, std::string_view error_code,
    std::string_view detail, std::int64_t now_ms) {
    std::scoped_lock lock(impl_->op_mutex);
    return impl_->mutate_and_release([&](OtaStateMachine& m) { return m.record_install_result(job_id, success, error_code, detail, now_ms); }, 200);
}
JobApiResponse OtaJobService::enter_boot_trial(std::string_view job_id, std::string_view booted_slot,
    std::string_view booted_version, std::int64_t now_ms) {
    std::scoped_lock lock(impl_->op_mutex);
    return impl_->mutate([&](OtaStateMachine& m) { return m.enter_boot_trial(job_id, booted_slot, booted_version, now_ms); }, 200);
}
JobApiResponse OtaJobService::evaluate_trial_health(std::string_view job_id, const TrialHealthGateInput& in, std::int64_t now_ms) {
    std::scoped_lock lock(impl_->op_mutex);
    return impl_->mutate([&](OtaStateMachine& m) { return m.evaluate_trial_health(job_id, in, now_ms); }, 200);
}
JobApiResponse OtaJobService::mark_reported(std::string_view job_id, std::int64_t now_ms) {
    std::scoped_lock lock(impl_->op_mutex);
    return impl_->mutate_and_release([&](OtaStateMachine& m) { return m.mark_reported(job_id, now_ms); }, 200);
}
JobApiResponse OtaJobService::cancel_job(std::string_view job_id, std::string_view reason, std::int64_t now_ms) {
    std::scoped_lock lock(impl_->op_mutex);
    auto& i = *impl_;
    const auto before = i.machine->snapshot();
    const bool maintenance_requested = before.job_id == job_id &&
        (i.hold_jobs.contains(before.job_id) || before.stage == JobStage::waiting_maintenance || before.stage == JobStage::deferred);
    auto r = i.mutate([&](OtaStateMachine& m) { return m.cancel_job(job_id, reason, now_ms); }, 200);
    if (r.accepted && !r.idempotent_replay && maintenance_requested && i.maintenance != nullptr) {
        i.maintenance->release_hold(before.job_id, "op-" + before.job_id, reason);
        i.hold_jobs.erase(before.job_id);
    }
    return r;
}
JobApiResponse OtaJobService::reset_to_idle() {
    std::scoped_lock lock(impl_->op_mutex);
    return impl_->mutate([](OtaStateMachine& m) { return m.reset_to_idle(); }, 200);
}

JobApiResponse OtaJobService::get_job(std::string_view job_id) const {
    std::scoped_lock lock(impl_->view_mutex);
    const auto& v = impl_->view;
    JobApiResponse r;
    r.slots = v.slots;
    if (!job_id.empty() && v.current.job_id == job_id) {
        r.status = 200; r.accepted = true; r.reason = "ok"; r.snapshot = v.current;
        return r;
    }
    for (const auto& s : v.recent) {
        if (s.job_id == job_id) {
            r.status = 200; r.accepted = true; r.reason = "ok"; r.snapshot = s;
            return r;
        }
    }
    r.status = 404; r.reason = "job_not_found";
    return r;
}
OtaJobSnapshot OtaJobService::current_job() const {
    std::scoped_lock lock(impl_->view_mutex);
    return impl_->view.current;
}
OtaSlotState OtaJobService::current_slots() const {
    std::scoped_lock lock(impl_->view_mutex);
    return impl_->view.slots;
}
std::vector<OtaJobSnapshot> OtaJobService::recent_jobs() const {
    std::scoped_lock lock(impl_->view_mutex);
    return impl_->view.recent;
}
std::string OtaJobService::format_status_json() const {
    View v;
    {
        std::scoped_lock lock(impl_->view_mutex);
        v = impl_->view;
    }
    const bool active = v.current.stage != JobStage::idle && !is_terminal_stage(v.current.stage);
    json recent = json::array();
    for (const auto& s : v.recent) { recent.push_back(snapshot_json(s)); }
    json doc = {{"current_version", v.slots.current_version}, {"last_good_version", v.slots.last_good_version},
        {"active_slot", v.slots.active_slot}, {"inactive_slot", v.slots.inactive_slot},
        {"last_good_slot", v.slots.last_good_slot},
        {"candidate_version", active ? v.current.target_version : std::string()},
        {"current_job", v.current.stage == JobStage::idle ? json(nullptr) : snapshot_json(v.current)},
        {"recent_jobs", std::move(recent)}};
    return doc.dump();
}
}  // namespace sbk::edge::update
