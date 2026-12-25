#include <sbk_edge/update/state_machine.hpp>

#include <nlohmann/json.hpp>
#include <openssl/crypto.h>
#include <openssl/evp.h>

#include <array>
#include <initializer_list>
#include <mutex>
#include <stdexcept>
#include <utility>
#include <vector>

namespace sbk::edge::update {
namespace {
using json = nlohmann::json;
constexpr std::size_t max_state_json_bytes = 64 * 1024;
constexpr std::size_t max_detail_bytes = 256;
constexpr std::uint32_t max_boot_attempt_limit = 5;

constexpr std::array<std::pair<JobStage, const char*>, 15> stage_names{{
    {JobStage::idle, "idle"}, {JobStage::offered, "offered"}, {JobStage::downloading, "downloading"},
    {JobStage::verified, "verified"}, {JobStage::preflight_passed, "preflight_passed"},
    {JobStage::waiting_maintenance, "waiting_maintenance"}, {JobStage::deferred, "deferred"},
    {JobStage::installing, "installing"}, {JobStage::pending_reboot, "pending_reboot"},
    {JobStage::boot_trial, "boot_trial"}, {JobStage::confirmed, "confirmed"}, {JobStage::rollback, "rollback"},
    {JobStage::reported, "reported"}, {JobStage::cancelled, "cancelled"}, {JobStage::failed, "failed"}}};
constexpr std::array<std::pair<JobSource, const char*>, 3> source_names{{
    {JobSource::web, "web"}, {JobSource::mqtt, "mqtt"}, {JobSource::cloud, "cloud"}}};

bool in_range(char c, char lo, char hi) { return c >= lo && c <= hi; }
bool all_of_class(std::string_view v, std::size_t max, bool (*ok)(char)) {
    if (v.empty() || v.size() > max) { return false; }
    for (const char c : v) { if (!ok(c)) { return false; } }
    return true;
}
bool slot_char(char c) { return in_range(c, 'a', 'z') || in_range(c, '0', '9') || c == '_' || c == '-'; }
bool id_char(char c) { return in_range(c, 'A', 'Z') || in_range(c, 'a', 'z') || in_range(c, '0', '9') || c == '.' || c == '_' || c == ':' || c == '-'; }
bool version_char(char c) { return in_range(c, 'A', 'Z') || in_range(c, 'a', 'z') || in_range(c, '0', '9') || c == '.' || c == '_' || c == '+' || c == '-'; }
bool code_char(char c) { return in_range(c, 'a', 'z') || in_range(c, '0', '9') || c == '_'; }
bool valid_slot(std::string_view v) { return all_of_class(v, 32, slot_char); }
bool valid_id(std::string_view v) { return all_of_class(v, 128, id_char); }
bool valid_version(std::string_view v) { return all_of_class(v, 64, version_char); }
bool valid_code(std::string_view v) { return all_of_class(v, 64, code_char); }
bool valid_sha256(std::string_view v) {
    if (v.size() != 64) { return false; }
    for (const char c : v) { if (!(in_range(c, '0', '9') || in_range(c, 'a', 'f'))) { return false; } }
    return true;
}
std::string clean_code(std::string_view v, const char* fallback) { return valid_code(v) ? std::string(v) : std::string(fallback); }
std::string clean_detail(std::string_view v) {
    std::string out(v.substr(0, max_detail_bytes));
    for (char& c : out) { if (static_cast<unsigned char>(c) < 0x20 || c == 0x7f) { c = '?'; } }
    return out;
}
bool same_digest(std::string_view a, std::string_view b) {
    return a.size() == b.size() && CRYPTO_memcmp(a.data(), b.data(), a.size()) == 0;
}
std::string sha256_hex(std::string_view bytes) {
    std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
    unsigned count = 0;
    if (EVP_Digest(bytes.data(), bytes.size(), digest.data(), &count, EVP_sha256(), nullptr) != 1 || count != 32) {
        throw std::runtime_error("state_machine_hash");
    }
    static constexpr char hex[] = "0123456789abcdef";
    std::string out;
    out.reserve(64);
    for (unsigned i = 0; i < count; ++i) { out.push_back(hex[digest[i] >> 4]); out.push_back(hex[digest[i] & 0x0f]); }
    return out;
}
bool valid_slots(const OtaSlotState& s) {
    return valid_slot(s.active_slot) && valid_slot(s.inactive_slot) && valid_slot(s.last_good_slot)
        && s.active_slot != s.inactive_slot && valid_version(s.current_version) && valid_version(s.last_good_version)
        && (s.last_good_slot == s.active_slot || s.last_good_slot == s.inactive_slot);
}
const char* validate_offer(const OtaJobOffer& o, std::uint64_t max_bytes) {
    if (!valid_id(o.job_id)) { return "invalid_offer_job_id"; }
    if (!valid_id(o.idempotency_key)) { return "invalid_offer_idempotency_key"; }
    if (!valid_id(o.release_id)) { return "invalid_offer_release_id"; }
    if (!valid_version(o.target_version)) { return "invalid_offer_target_version"; }
    if (!valid_sha256(o.artifact_sha256)) { return "invalid_offer_artifact_sha256"; }
    if (o.artifact_bytes == 0 || o.artifact_bytes > max_bytes) { return "invalid_offer_artifact_bytes"; }
    if (o.max_boot_attempts < 1 || o.max_boot_attempts > max_boot_attempt_limit) { return "invalid_offer_max_boot_attempts"; }
    return nullptr;
}
std::optional<JobStage> parse_stage(std::string_view name) {
    for (const auto& [stage, text] : stage_names) { if (name == text) { return stage; } }
    return std::nullopt;
}
std::optional<JobSource> parse_source(std::string_view name) {
    for (const auto& [source, text] : source_names) { if (name == text) { return source; } }
    return std::nullopt;
}
bool pre_install_stage(JobStage s) {
    return s == JobStage::offered || s == JobStage::downloading || s == JobStage::verified || s == JobStage::preflight_passed
        || s == JobStage::waiting_maintenance || s == JobStage::deferred || s == JobStage::installing || s == JobStage::pending_reboot;
}
}

const char* to_string(JobStage stage) noexcept {
    for (const auto& [value, text] : stage_names) { if (value == stage) { return text; } }
    return "unknown";
}
const char* to_string(JobSource source) noexcept {
    for (const auto& [value, text] : source_names) { if (value == source) { return text; } }
    return "unknown";
}

struct OtaStateMachine::Impl {
    struct Job {
        OtaJobOffer offer;
        JobStage stage{JobStage::offered};
        std::string target_slot;
        std::uint64_t bytes_received{};
        std::uint32_t attempts{};
        std::string error_code, error_detail;
        std::int64_t entered_ms{};
    };
    struct Completed {
        std::string key, job_id, release_id, sha;
        std::uint64_t bytes{};
        JobStage stage{JobStage::reported};
    };
    mutable std::mutex mutex;
    OtaSlotState slots;
    std::uint64_t max_bytes{default_max_artifact_bytes};
    std::optional<Job> job;
    std::optional<Completed> completed;
    std::uint64_t revision{};

    OtaJobSnapshot snap() const {
        OtaJobSnapshot s;
        s.active_slot = slots.active_slot;
        s.last_good_slot = slots.last_good_slot;
        s.revision = revision;
        if (job) {
            const auto& j = *job;
            s.stage = j.stage; s.job_id = j.offer.job_id; s.idempotency_key = j.offer.idempotency_key; s.source = j.offer.source;
            s.release_id = j.offer.release_id; s.target_version = j.offer.target_version; s.artifact_sha256 = j.offer.artifact_sha256;
            s.artifact_bytes = j.offer.artifact_bytes; s.target_slot = j.target_slot;
            s.progress_percent = progress(j);
            s.boot_attempts_used = j.attempts; s.max_boot_attempts = j.offer.max_boot_attempts;
            s.error_code = j.error_code; s.error_detail = j.error_detail; s.stage_entered_at_ms = j.entered_ms;
        }
        return s;
    }
    static std::uint32_t progress(const Job& j) {
        if (j.stage >= JobStage::verified && j.stage <= JobStage::reported) { return 100; }
        return static_cast<std::uint32_t>(j.bytes_received * 100 / j.offer.artifact_bytes);
    }
    TransitionResult ok(const char* reason = "ok") const { return {true, false, reason, snap()}; }
    TransitionResult deny(const char* reason) const { return {false, false, reason, snap()}; }
    TransitionResult replay(const OtaJobSnapshot& s) const { return {true, true, "idempotent_replay", s}; }
    OtaJobSnapshot completed_snap() const {
        auto s = snap();
        const auto& c = *completed;
        s.stage = c.stage; s.job_id = c.job_id; s.idempotency_key = c.key; s.release_id = c.release_id;
        s.artifact_sha256 = c.sha; s.artifact_bytes = c.bytes;
        return s;
    }
    // Trả về lý do từ chối nếu job_id/stage không khớp.
    const char* guard(std::string_view job_id, std::initializer_list<JobStage> allowed) const {
        if (!job) { return "no_active_job"; }
        if (job->offer.job_id != job_id) { return "job_id_mismatch"; }
        for (const auto s : allowed) { if (job->stage == s) { return nullptr; } }
        return "invalid_stage_transition";
    }
    void enter(JobStage stage, std::int64_t now_ms) { job->stage = stage; job->entered_ms = now_ms; ++revision; }
    TransitionResult fail(std::string_view code, std::string_view detail, const char* fallback, std::int64_t now_ms) {
        job->error_code = clean_code(code, fallback); job->error_detail = clean_detail(detail);
        enter(JobStage::failed, now_ms);
        return ok();
    }
    // Slot active quay về last_good; slot đã thử trở lại làm inactive.
    void revert_to_last_good() {
        const auto target = job->target_slot;
        slots.active_slot = slots.last_good_slot;
        slots.inactive_slot = target;
    }
    TransitionResult rollback(std::string_view code, std::int64_t now_ms) {
        revert_to_last_good();
        job->error_code = clean_code(code, "rollback"); job->error_detail.clear();
        enter(JobStage::rollback, now_ms);
        return ok();
    }
    void archive_job() {
        const auto& j = *job;
        completed = Completed{j.offer.idempotency_key, j.offer.job_id, j.offer.release_id, j.offer.artifact_sha256, j.offer.artifact_bytes, j.stage};
    }
};

OtaStateMachine::OtaStateMachine(OtaSlotState slots, std::uint64_t max_artifact_bytes) : impl_(std::make_unique<Impl>()) {
    if (!valid_slots(slots) || slots.active_slot != slots.last_good_slot || max_artifact_bytes == 0) {
        throw std::invalid_argument("invalid_slot_state");
    }
    impl_->slots = std::move(slots);
    impl_->max_bytes = max_artifact_bytes;
}
OtaStateMachine::OtaStateMachine(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
OtaStateMachine::~OtaStateMachine() = default;
OtaStateMachine::OtaStateMachine(OtaStateMachine&&) noexcept = default;
OtaStateMachine& OtaStateMachine::operator=(OtaStateMachine&&) noexcept = default;

TransitionResult OtaStateMachine::offer_job(const OtaJobOffer& offer, std::int64_t now_ms) {
    std::scoped_lock lock(impl_->mutex);
    auto& m = *impl_;
    if (const char* bad = validate_offer(offer, m.max_bytes)) { return m.deny(bad); }
    auto same_payload = [&](std::string_view job_id, std::string_view release, std::string_view sha, std::uint64_t bytes) {
        return job_id == offer.job_id && release == offer.release_id && sha == offer.artifact_sha256 && bytes == offer.artifact_bytes;
    };
    if (m.job && m.job->offer.idempotency_key == offer.idempotency_key) {
        const auto& o = m.job->offer;
        return same_payload(o.job_id, o.release_id, o.artifact_sha256, o.artifact_bytes) ? m.replay(m.snap()) : m.deny("idempotency_conflict");
    }
    if (m.job && !is_terminal_stage(m.job->stage)) { return m.deny("busy_other_job_active"); }
    if (m.completed && m.completed->key == offer.idempotency_key) {
        const auto& c = *m.completed;
        return same_payload(c.job_id, c.release_id, c.sha, c.bytes) ? m.replay(m.completed_snap()) : m.deny("idempotency_conflict");
    }
    if (m.job) { m.archive_job(); }
    Impl::Job job;
    job.offer = offer; job.stage = JobStage::offered; job.target_slot = m.slots.inactive_slot; job.entered_ms = now_ms;
    m.job = std::move(job);
    ++m.revision;
    return m.ok();
}

TransitionResult OtaStateMachine::begin_download(std::string_view job_id, std::int64_t now_ms) {
    std::scoped_lock lock(impl_->mutex);
    auto& m = *impl_;
    if (const char* r = m.guard(job_id, {JobStage::offered})) { return m.deny(r); }
    m.job->bytes_received = 0;
    m.enter(JobStage::downloading, now_ms);
    return m.ok();
}

TransitionResult OtaStateMachine::update_download_progress(std::string_view job_id, std::uint64_t bytes_received, std::int64_t) {
    std::scoped_lock lock(impl_->mutex);
    auto& m = *impl_;
    if (const char* r = m.guard(job_id, {JobStage::downloading})) { return m.deny(r); }
    if (bytes_received > m.job->offer.artifact_bytes) { return m.deny("progress_exceeds_artifact_bytes"); }
    if (bytes_received < m.job->bytes_received) { return m.deny("progress_not_monotonic"); }
    if (bytes_received != m.job->bytes_received) { m.job->bytes_received = bytes_received; ++m.revision; }
    return m.ok();
}

TransitionResult OtaStateMachine::complete_download_and_verify(std::string_view job_id, std::string_view verified_sha256,
    std::uint64_t verified_bytes, bool signature_valid, std::int64_t now_ms) {
    std::scoped_lock lock(impl_->mutex);
    auto& m = *impl_;
    if (const char* r = m.guard(job_id, {JobStage::downloading})) { return m.deny(r); }
    if (!signature_valid || !same_digest(verified_sha256, m.job->offer.artifact_sha256) || verified_bytes != m.job->offer.artifact_bytes) {
        return m.fail("verification_failed", signature_valid ? "artifact_hash_or_size_mismatch" : "signature_invalid", "verification_failed", now_ms);
    }
    m.job->bytes_received = m.job->offer.artifact_bytes;
    m.enter(JobStage::verified, now_ms);
    return m.ok();
}

TransitionResult OtaStateMachine::fail_download(std::string_view job_id, std::string_view error_code, std::string_view detail, std::int64_t now_ms) {
    std::scoped_lock lock(impl_->mutex);
    auto& m = *impl_;
    if (const char* r = m.guard(job_id, {JobStage::downloading})) { return m.deny(r); }
    return m.fail(error_code, detail, "download_failed", now_ms);
}

TransitionResult OtaStateMachine::record_preflight(std::string_view job_id, const PreflightVerdict& v, std::int64_t now_ms) {
    std::scoped_lock lock(impl_->mutex);
    auto& m = *impl_;
    if (const char* r = m.guard(job_id, {JobStage::verified})) { return m.deny(r); }
    const std::array<std::pair<bool, const char*>, 6> checks{{
        {v.board_compatible, "preflight_board_incompatible"}, {v.storage_ok, "preflight_storage_not_ok"},
        {v.bootloader_ready, "preflight_bootloader_not_ready"}, {v.schema_compatible, "preflight_schema_incompatible"},
        {v.credential_ok, "preflight_credential_not_ok"}, {v.version_allowed, "preflight_version_not_allowed"}}};
    for (const auto& [passed, code] : checks) {
        if (!passed) { return m.fail(code, v.detail, "preflight_failed", now_ms); }
    }
    m.enter(JobStage::preflight_passed, now_ms);
    return m.ok();
}

TransitionResult OtaStateMachine::request_maintenance(std::string_view job_id, std::int64_t now_ms) {
    std::scoped_lock lock(impl_->mutex);
    auto& m = *impl_;
    if (const char* r = m.guard(job_id, {JobStage::preflight_passed, JobStage::deferred})) { return m.deny(r); }
    m.job->error_code.clear(); m.job->error_detail.clear();
    m.enter(JobStage::waiting_maintenance, now_ms);
    return m.ok();
}

TransitionResult OtaStateMachine::record_maintenance_result(std::string_view job_id, MaintenanceDecision decision,
    std::string_view detail, std::int64_t now_ms) {
    std::scoped_lock lock(impl_->mutex);
    auto& m = *impl_;
    if (const char* r = m.guard(job_id, {JobStage::waiting_maintenance})) { return m.deny(r); }
    switch (decision) {
    case MaintenanceDecision::granted:
        m.job->error_code.clear(); m.job->error_detail.clear();
        m.enter(JobStage::installing, now_ms);
        return m.ok();
    case MaintenanceDecision::deferred_unsafe_state: m.job->error_code = "deferred_unsafe_state"; break;
    case MaintenanceDecision::deferred_outside_window: m.job->error_code = "deferred_outside_window"; break;
    case MaintenanceDecision::timed_out: m.job->error_code = "maintenance_timed_out"; break;
    default: return m.deny("invalid_maintenance_decision");
    }
    m.job->error_detail = clean_detail(detail);
    m.enter(JobStage::deferred, now_ms);
    return m.ok();
}

TransitionResult OtaStateMachine::record_install_result(std::string_view job_id, bool success, std::string_view error_code,
    std::string_view detail, std::int64_t now_ms) {
    std::scoped_lock lock(impl_->mutex);
    auto& m = *impl_;
    if (const char* r = m.guard(job_id, {JobStage::installing})) { return m.deny(r); }
    if (!success) { return m.fail(error_code, detail, "install_failed", now_ms); }
    m.enter(JobStage::pending_reboot, now_ms);
    return m.ok();
}

TransitionResult OtaStateMachine::enter_boot_trial(std::string_view job_id, std::string_view booted_slot,
    std::string_view booted_version, std::int64_t now_ms) {
    std::scoped_lock lock(impl_->mutex);
    auto& m = *impl_;
    if (const char* r = m.guard(job_id, {JobStage::pending_reboot, JobStage::boot_trial})) { return m.deny(r); }
    if (!valid_slot(booted_slot) || !valid_version(booted_version)) { return m.deny("invalid_boot_report"); }
    auto& job = *m.job;
    if (booted_slot == m.slots.last_good_slot) {
        ++job.attempts;
        return m.rollback("bootloader_fallback_to_last_good", now_ms);
    }
    if (booted_slot != job.target_slot) { return m.deny("unexpected_boot_slot"); }
    if (booted_version != job.offer.target_version) { return m.deny("unexpected_boot_version"); }
    ++job.attempts;
    if (job.attempts > job.offer.max_boot_attempts) { return m.rollback("boot_attempts_exhausted", now_ms); }
    m.slots.active_slot = job.target_slot;
    m.slots.inactive_slot = m.slots.last_good_slot;
    if (job.stage == JobStage::boot_trial) { ++m.revision; } else { m.enter(JobStage::boot_trial, now_ms); }
    return m.ok();
}

TransitionResult OtaStateMachine::evaluate_trial_health(std::string_view job_id, const TrialHealthGateInput& in, std::int64_t now_ms) {
    std::scoped_lock lock(impl_->mutex);
    auto& m = *impl_;
    if (const char* r = m.guard(job_id, {JobStage::boot_trial})) { return m.deny(r); }
    if (!in.binding_matches_job) { return m.deny("trial_binding_mismatch"); }
    if (in.required_capability_missing) { return m.rollback("required_capability_missing", now_ms); }
    const bool local_ok = in.data_writable && in.hardware_resolved && in.config_schema_valid && in.services_ipc_ready
        && in.runtime_heartbeat_ok && in.required_bus_ok;
    if (in.health_deadline_exceeded) { return m.rollback("health_deadline_exceeded", now_ms); }
    if (local_ok && in.stable_window_elapsed) {
        auto& job = *m.job;
        m.slots.last_good_slot = job.target_slot;
        m.slots.last_good_version = job.offer.target_version;
        m.slots.current_version = job.offer.target_version;
        job.error_code.clear(); job.error_detail.clear();
        m.enter(JobStage::confirmed, now_ms);
        return m.ok();
    }
    return m.ok("waiting_health");
}

TransitionResult OtaStateMachine::mark_reported(std::string_view job_id, std::int64_t now_ms) {
    std::scoped_lock lock(impl_->mutex);
    auto& m = *impl_;
    if (const char* r = m.guard(job_id, {JobStage::confirmed, JobStage::rollback})) { return m.deny(r); }
    m.enter(JobStage::reported, now_ms);
    return m.ok();
}

TransitionResult OtaStateMachine::cancel_job(std::string_view job_id, std::string_view reason, std::int64_t now_ms) {
    std::scoped_lock lock(impl_->mutex);
    auto& m = *impl_;
    if (!m.job) { return m.deny("no_active_job"); }
    if (m.job->offer.job_id != job_id) { return m.deny("job_id_mismatch"); }
    const auto stage = m.job->stage;
    if (stage == JobStage::installing || stage == JobStage::pending_reboot || stage == JobStage::boot_trial
        || stage == JobStage::confirmed || stage == JobStage::rollback) {
        return m.deny("cancel_forbidden_after_install_start");
    }
    if (!is_cancelable_stage(stage)) { return m.deny("invalid_stage_transition"); }
    m.job->error_code = "cancelled"; m.job->error_detail = clean_detail(reason);
    m.enter(JobStage::cancelled, now_ms);
    return m.ok();
}

TransitionResult OtaStateMachine::reset_to_idle() {
    std::scoped_lock lock(impl_->mutex);
    auto& m = *impl_;
    if (!m.job) { return m.ok("already_idle"); }
    if (!is_terminal_stage(m.job->stage)) { return m.deny("reset_requires_terminal_stage"); }
    m.archive_job();
    m.job.reset();
    ++m.revision;
    return m.ok();
}

OtaJobSnapshot OtaStateMachine::snapshot() const {
    std::scoped_lock lock(impl_->mutex);
    return impl_->snap();
}
OtaSlotState OtaStateMachine::slot_state() const {
    std::scoped_lock lock(impl_->mutex);
    return impl_->slots;
}

namespace {
json slots_json(const OtaSlotState& s) {
    return {{"active_slot", s.active_slot}, {"inactive_slot", s.inactive_slot}, {"last_good_slot", s.last_good_slot},
        {"current_version", s.current_version}, {"last_good_version", s.last_good_version}};
}
}

std::string OtaStateMachine::export_state_json() const {
    std::scoped_lock lock(impl_->mutex);
    const auto& m = *impl_;
    json body = {{"schema_version", 1}, {"revision", m.revision}, {"slot_state", slots_json(m.slots)}};
    if (m.job) {
        const auto& j = *m.job;
        body["job"] = {{"job_id", j.offer.job_id}, {"idempotency_key", j.offer.idempotency_key},
            {"source", to_string(j.offer.source)}, {"release_id", j.offer.release_id},
            {"target_version", j.offer.target_version}, {"artifact_sha256", j.offer.artifact_sha256},
            {"artifact_bytes", j.offer.artifact_bytes}, {"max_boot_attempts", j.offer.max_boot_attempts},
            {"stage", to_string(j.stage)}, {"target_slot", j.target_slot}, {"bytes_received", j.bytes_received},
            {"boot_attempts_used", j.attempts}, {"error_code", j.error_code}, {"error_detail", j.error_detail},
            {"stage_entered_at_ms", j.entered_ms}};
    }
    if (m.completed) {
        const auto& c = *m.completed;
        body["last_completed"] = {{"idempotency_key", c.key}, {"job_id", c.job_id}, {"release_id", c.release_id},
            {"artifact_sha256", c.sha}, {"artifact_bytes", c.bytes}, {"stage", to_string(c.stage)}};
    }
    const auto digest = sha256_hex(body.dump());
    body["state_sha256"] = digest;
    return body.dump();
}

namespace {
std::string str_field(const json& o, const char* key) {
    const auto& v = o.at(key);
    if (!v.is_string()) { throw std::invalid_argument("type"); }
    return v.get<std::string>();
}
std::uint64_t u64_field(const json& o, const char* key) {
    const auto& v = o.at(key);
    if (!v.is_number_unsigned()) { throw std::invalid_argument("type"); }
    return v.get<std::uint64_t>();
}
std::int64_t i64_field(const json& o, const char* key) {
    const auto& v = o.at(key);
    if (!v.is_number_integer()) { throw std::invalid_argument("type"); }
    return v.get<std::int64_t>();
}
std::uint32_t u32_field(const json& o, const char* key) {
    const auto v = u64_field(o, key);
    if (v > 0xFFFFFFFFULL) { throw std::invalid_argument("range"); }
    return static_cast<std::uint32_t>(v);
}
void exact_keys(const json& o, std::size_t count) {
    if (!o.is_object() || o.size() != count) { throw std::invalid_argument("keys"); }
}
}

std::optional<OtaStateMachine> OtaStateMachine::restore_from_state_json(std::string_view text, std::string* error_out,
    std::uint64_t max_artifact_bytes) {
    auto fail = [&](const char* code) -> std::optional<OtaStateMachine> {
        if (error_out) { *error_out = code; }
        return std::nullopt;
    };
    if (text.empty() || text.size() > max_state_json_bytes) { return fail("state_json_size_invalid"); }
    json doc = json::parse(text.begin(), text.end(), nullptr, false);
    if (doc.is_discarded() || !doc.is_object()) { return fail("state_json_malformed"); }
    try {
        const bool has_job = doc.contains("job"), has_completed = doc.contains("last_completed");
        exact_keys(doc, 4 + (has_job ? 1U : 0U) + (has_completed ? 1U : 0U));
        if (!doc.at("schema_version").is_number_unsigned() || doc.at("schema_version").get<std::uint64_t>() != 1) {
            return fail("schema_version_unsupported");
        }
        const std::string claimed = str_field(doc, "state_sha256");
        json body = doc;
        body.erase("state_sha256");
        if (!same_digest(claimed, sha256_hex(body.dump()))) { return fail("state_sha256_mismatch"); }

        auto impl = std::make_unique<Impl>();
        impl->max_bytes = max_artifact_bytes;
        impl->revision = u64_field(doc, "revision");
        const auto& s = doc.at("slot_state");
        exact_keys(s, 5);
        impl->slots = {str_field(s, "active_slot"), str_field(s, "inactive_slot"), str_field(s, "last_good_slot"),
            str_field(s, "current_version"), str_field(s, "last_good_version")};
        if (!valid_slots(impl->slots)) { return fail("state_invalid"); }
        if (has_job) {
            const auto& j = doc.at("job");
            exact_keys(j, 15);
            Impl::Job job;
            const auto source = parse_source(str_field(j, "source"));
            const auto stage = parse_stage(str_field(j, "stage"));
            if (!source || !stage || *stage == JobStage::idle) { return fail("state_invalid"); }
            job.offer = {str_field(j, "job_id"), str_field(j, "idempotency_key"), *source, str_field(j, "release_id"),
                str_field(j, "target_version"), str_field(j, "artifact_sha256"), u64_field(j, "artifact_bytes"), u32_field(j, "max_boot_attempts")};
            job.stage = *stage; job.target_slot = str_field(j, "target_slot"); job.bytes_received = u64_field(j, "bytes_received");
            job.attempts = u32_field(j, "boot_attempts_used"); job.error_code = str_field(j, "error_code");
            job.error_detail = str_field(j, "error_detail"); job.entered_ms = i64_field(j, "stage_entered_at_ms");
            if (validate_offer(job.offer, max_artifact_bytes) || !valid_slot(job.target_slot)
                || job.bytes_received > job.offer.artifact_bytes || job.attempts > job.offer.max_boot_attempts + 1U
                || job.error_detail.size() > max_detail_bytes || (!job.error_code.empty() && !valid_code(job.error_code))) {
                return fail("state_invalid");
            }
            const auto& sl = impl->slots;
            bool consistent;
            if (pre_install_stage(job.stage)) { consistent = job.target_slot == sl.inactive_slot && sl.active_slot == sl.last_good_slot; }
            else if (job.stage == JobStage::boot_trial) { consistent = job.target_slot == sl.active_slot && sl.last_good_slot == sl.inactive_slot; }
            else { consistent = sl.active_slot == sl.last_good_slot; }
            if (job.stage == JobStage::confirmed) { consistent = consistent && job.target_slot == sl.last_good_slot && job.offer.target_version == sl.last_good_version; }
            if (!consistent) { return fail("state_invalid"); }
            impl->job = std::move(job);
        } else if (impl->slots.active_slot != impl->slots.last_good_slot) {
            return fail("state_invalid");
        }
        if (has_completed) {
            const auto& c = doc.at("last_completed");
            exact_keys(c, 6);
            const auto stage = parse_stage(str_field(c, "stage"));
            if (!stage || !is_terminal_stage(*stage)) { return fail("state_invalid"); }
            Impl::Completed done{str_field(c, "idempotency_key"), str_field(c, "job_id"), str_field(c, "release_id"),
                str_field(c, "artifact_sha256"), u64_field(c, "artifact_bytes"), *stage};
            if (!valid_id(done.key) || !valid_id(done.job_id) || !valid_id(done.release_id) || !valid_sha256(done.sha)
                || done.bytes == 0 || done.bytes > max_artifact_bytes) {
                return fail("state_invalid");
            }
            impl->completed = std::move(done);
        }
        return OtaStateMachine(std::move(impl));
    } catch (const std::exception&) {
        return fail("state_json_malformed");
    }
}
}
