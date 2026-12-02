#include <sbk_edge/update/development/file_backend.hpp>
#include "clock_support.hpp"
#include <nlohmann/json.hpp>
#include <openssl/evp.h>
#include <algorithm>
#include <array>
#include <initializer_list>
#include <set>
#include <stdexcept>
#include <utility>
#include <vector>

namespace sbk::edge::update::development {
namespace {
using Json = nlohmann::json;
constexpr std::string_view current_name = "backend.json", next_name = "backend.next";
constexpr std::size_t max_record = 4096;
void require(bool value) { if (!value) { throw std::invalid_argument("file_backend_record"); } }
template<class Bytes> bool present(const Bytes& value) { return std::any_of(value.begin(), value.end(), [](auto b) { return b != 0; }); }
template<class Bytes> std::string hex(const Bytes& bytes) {
    constexpr char digits[] = "0123456789abcdef"; std::string out;
    out.reserve(bytes.size() * 2); for (const auto b : bytes) { out += digits[b >> 4U]; out += digits[b & 15U]; } return out;
}
template<class Bytes> Bytes unhex(const Json& value) {
    require(value.is_string()); const auto& text = value.get_ref<const std::string&>(); Bytes out{};
    require(text.size() == 2 * out.size());
    const auto nibble = [](char c) -> unsigned {
        if (c >= '0' && c <= '9') { return static_cast<unsigned>(c - '0'); }
        require(c >= 'a' && c <= 'f'); return static_cast<unsigned>(c - 'a' + 10);
    };
    for (std::size_t i = 0; i < out.size(); ++i) { out[i] = static_cast<std::uint8_t>(16*nibble(text[2*i]) + nibble(text[2*i+1])); }
    return out;
}
void exact(const Json& x, std::initializer_list<std::string_view> fields) {
    require(x.is_object() && x.size() == fields.size()); for (const auto key : fields) { require(x.contains(key)); }
}
std::int64_t number(const Json& x, std::int64_t high = INT64_MAX / 4) {
    require(x.is_number_integer() && x >= 0 && x <= high); return x.get<std::int64_t>();
}
Json parse(std::string_view bytes) {
    require(!bytes.empty() && bytes.size() <= max_record); std::vector<std::set<std::string>> keys;
    return Json::parse(bytes, [&](int depth, Json::parse_event_t event, Json& value) {
        require(depth <= 8);
        if (event == Json::parse_event_t::object_start) { keys.emplace_back(); }
        if (event == Json::parse_event_t::key) { require(keys.back().insert(value.get<std::string>()).second); }
        if (event == Json::parse_event_t::object_end) { keys.pop_back(); } return true;
    });
}
Digest raw_digest(std::string_view bytes) {
    Digest out{}; unsigned count{};
    if (::EVP_Digest(bytes.data(), bytes.size(), out.data(), &count, EVP_sha256(), nullptr) != 1 || count != out.size()) {
        throw std::runtime_error("file_backend_hash");
    } return out;
}
std::string digest(const Json& value) { return hex(raw_digest(value.dump())); }
bool valid(ServiceContext x) { return present(x.hardware) && present(x.config) && present(x.data); }
Json context(ServiceContext x) { return Json{{"hardware", hex(x.hardware)}, {"config", hex(x.config)}, {"data", hex(x.data)}}; }
ServiceContext context(const Json& x) {
    exact(x, {"hardware", "config", "data"}); ServiceContext out{unhex<Digest>(x.at("hardware")), unhex<Digest>(x.at("config")), unhex<Digest>(x.at("data"))};
    require(valid(out)); return out;
}
void valid(const LabAdmission& a) {
    const TrialHealthGate gate(a.binding, a.policy, a.begin);
    require(!a.fallback || valid(*a.fallback));
}
Json admission(const LabAdmission& a) {
    valid(a); const auto& b = a.binding; const auto& p = a.policy;
    return {{"format", "sbk.edge.file-backend-admission"}, {"version", 1},
        {"binding", {{"job", hex(b.job)}, {"boot", hex(b.boot)}, {"release", hex(b.release)}, {"hardware", hex(b.hardware)},
            {"config", hex(b.config)}, {"data", hex(b.data)}, {"attempt", b.attempt}, {"slot", b.slot}}},
        {"policy", {{"probation_ms", p.probation_ms}, {"deadline_ms", p.deadline_ms}, {"max_age_ms", p.max_age_ms},
            {"max_gap_ms", p.max_gap_ms}, {"suspend_ms", p.suspend_ms}, {"require_time", p.require_time}}},
        {"begin", {{"monotonic_ms", a.begin.monotonic_ms}, {"boottime_ms", a.begin.boottime_ms}}},
        {"fallback", a.fallback ? context(*a.fallback) : Json(nullptr)}};
}
struct Record {
    unsigned revision{1}; BackendPhase phase{BackendPhase::trial}; Identity operation{}, receipt_boot{};
    bool operator==(const Record&) const = default;
};
Json payload(const Record& r, const std::string& fingerprint) {
    return {{"format", "sbk.edge.file-backend"}, {"version", file_backend_storage_format_version}, {"admission", fingerprint}, {"revision", r.revision},
        {"phase", static_cast<int>(r.phase)}, {"operation", hex(r.operation)}, {"receipt_boot", hex(r.receipt_boot)}};
}
std::string encode(const Record& r, const std::string& fingerprint) {
    const auto p = payload(r, fingerprint); return Json{{"payload", p}, {"sha256", digest(p)}}.dump();
}
Record decode(std::string_view bytes, const std::string& fingerprint, const Identity& original) {
    const auto x = parse(bytes); exact(x, {"payload", "sha256"}); const auto& p = x.at("payload");
    exact(p, {"format", "version", "admission", "revision", "phase", "operation", "receipt_boot"});
    require(x.at("sha256") == digest(p) && p.at("format") == "sbk.edge.file-backend" && number(p.at("version"), file_backend_storage_format_version) == file_backend_storage_format_version && p.at("admission") == fingerprint);
    Record r{static_cast<unsigned>(number(p.at("revision"), 4)), static_cast<BackendPhase>(number(p.at("phase"), 5)),
        unhex<Identity>(p.at("operation")), unhex<Identity>(p.at("receipt_boot"))};
    require(r.revision > 0 && (r.phase == BackendPhase::trial || r.phase == BackendPhase::confirmed || r.phase == BackendPhase::rollback_pending || r.phase == BackendPhase::rolled_back));
    require(present(r.operation) == (r.phase != BackendPhase::trial));
    require((r.phase == BackendPhase::trial && r.revision == 1 && !present(r.receipt_boot)) ||
        (r.phase == BackendPhase::confirmed && r.revision == 2 && r.receipt_boot == original) ||
        (r.phase == BackendPhase::rollback_pending && (r.revision == 2 || r.revision == 3) && !present(r.receipt_boot)) ||
        (r.phase == BackendPhase::rolled_back && (r.revision == 3 || r.revision == 4) && present(r.receipt_boot) && r.receipt_boot != original));
    return r;
}
}
std::string encode_lab_admission(const LabAdmission& a) { return admission(a).dump(); }
LabAdmission decode_lab_admission(std::string_view bytes) {
    const auto x = parse(bytes); exact(x, {"format", "version", "binding", "policy", "begin", "fallback"});
    require(x.at("format") == "sbk.edge.file-backend-admission" && number(x.at("version"), 1) == 1);
    const auto& b = x.at("binding"); exact(b, {"job", "boot", "release", "hardware", "config", "data", "attempt", "slot"});
    const auto& p = x.at("policy"); exact(p, {"probation_ms", "deadline_ms", "max_age_ms", "max_gap_ms", "suspend_ms", "require_time"});
    const auto& c = x.at("begin"); exact(c, {"monotonic_ms", "boottime_ms"}); require(p.at("require_time").is_boolean());
    LabAdmission out{{unhex<Identity>(b.at("job")), unhex<Identity>(b.at("boot")), unhex<Digest>(b.at("release")),
        unhex<Digest>(b.at("hardware")), unhex<Digest>(b.at("config")), unhex<Digest>(b.at("data")),
        static_cast<std::uint32_t>(number(b.at("attempt"), 32)), b.at("slot").get<std::string>()},
        {number(p.at("probation_ms")), number(p.at("deadline_ms")), number(p.at("max_age_ms")), number(p.at("max_gap_ms")),
         number(p.at("suspend_ms")), p.at("require_time").get<bool>()}, {number(c.at("monotonic_ms")), number(c.at("boottime_ms"))}, {}};
    if (!x.at("fallback").is_null()) { out.fallback = context(x.at("fallback")); } valid(out); return out;
}
class FileTrialBackend::Impl {
public:
    Impl(std::unique_ptr<platform::DurableFiles> f, LabAdmission a, LabContextSource source)
        : files(std::move(f)), admitted(std::move(a)), platform(std::move(source)), fingerprint(digest(admission(admitted))) {
        require(files && platform);
    }
    ServiceContext primary() const { return {admitted.binding.hardware, admitted.binding.config, admitted.binding.data}; }
    bool matches(const LabPlatformContext& x, BackendPhase phase) const {
        if (!present(x.boot)) { return false; }
        if (phase == BackendPhase::rolled_back) { return admitted.fallback && x.active == *admitted.fallback && x.boot != admitted.binding.boot; }
        if (phase == BackendPhase::rollback_pending && x.boot != admitted.binding.boot) { return admitted.fallback && x.active == *admitted.fallback; }
        return x.active == primary() && (phase == BackendPhase::confirmed || x.boot == admitted.binding.boot);
    }
    bool live(const UpdateWindow& window, BackendPhase phase) const {
        const auto x = platform(); return x && matches(*x, phase) && window.live();
    }
    bool save(Record desired, const UpdateWindow& window, BackendPhase required_context) {
        const auto bytes = encode(desired, fingerprint);
        auto fail = [&] { current.reset(); return false; };
        if (!window.live() || !files->check_root().ok()) { return fail(); }
        const auto space = files->space(); if (!space.ok() || space.available_bytes < 64U*1024U + max_record) { return fail(); }
        if (!files->write_new(next_name, bytes).ok()) { return fail(); }
        // The marker rename IS the model effect. Never use the lease checked
        // before file write/fsync as authority for a later effect.
        if (!files->check_root().ok() || !live(window, required_context)) { return fail(); }
        pending = desired;
        if (!files->replace_file(next_name, current_name).ok() || !files->sync_directory("").ok() || !files->check_root().ok()) { return fail(); }
        current = verified = desired; pending.reset(); return true;
    }
    bool open(const UpdateWindow& window, bool provision) {
        current.reset();
        if (!window.live() || !files->check_root().ok()) { return false; }
        const auto entries = files->list("", 4); if (!entries.ok()) { return false; }
        bool temporary = false;
        for (const auto& e : entries.entries) {
            observed_storage = observed_storage || e.name != "owner.lock";
            if (e.directory || (e.name != "owner.lock" && e.name != current_name && e.name != next_name)) { return false; }
            temporary = temporary || e.name == next_name;
        }
        const auto bytes = files->read(current_name, max_record);
        if (bytes.error == platform::FileError::missing) {
            if (!provision || known || observed_storage || temporary || !live(window, BackendPhase::trial)) { return false; }
            TrialHealthGate gate(admitted.binding, admitted.policy, admitted.begin);
            const auto now = window.clock.now(); if (!now || gate.evaluate(*now).decision == TrialDecision::rejected) { return false; }
            known = observed_storage = true; return save({}, window, BackendPhase::trial);
        }
        if (!bytes.ok()) { return false; }
        observed_storage = true;
        const auto value = decode(bytes.bytes, fingerprint, admitted.binding.boot);
        if (known && ((!verified || value != *verified) && (!pending || value != *pending))) { return false; }
        if (temporary && !files->remove_file(next_name).ok()) { return false; }
        // An unchanged verified marker needs no heartbeat fsync. Reconcile an
        // uncertain/new publication or orphan cleanup before trusting it.
        if ((!verified || value != *verified || pending || temporary) && !files->sync_directory("").ok()) { return false; }
        if (!files->check_root().ok() || !window.live()) { return false; }
        current = verified = value; pending.reset(); known = true; return true;
    }
    BackendObservation inspect(const UpdateWindow& window) {
        if (!open(window, false)) { return {}; }
        const auto x = platform(); const auto now = window.clock.now();
        if (!x || !matches(*x, current->phase) || !now || !window.live()) { return {}; }
        return {admitted.binding, admitted.policy, admitted.begin, x->boot, current->operation, now->monotonic_ms,
            admitted.binding.attempt, current->phase, true, admitted.fallback.has_value()};
    }
    std::optional<FileBackendStorageObservation> inspect_storage(const UpdateWindow& window) {
        const auto began = window.sample();
        if (!began || window.deadline_ms - window.issued.monotonic_ms > file_backend_inspection_max_ms || !current || pending) { return {}; }
        auto fail = [&]() -> std::optional<FileBackendStorageObservation> { current.reset(); return {}; };
        const auto before = platform();
        if (!before || !matches(*before, current->phase)) { return {}; }
        if (!files->check_root().ok()) { return fail(); }
        const auto entries = files->list("", 3);
        if (!entries.ok() || entries.entries.size() != 2 || std::any_of(entries.entries.begin(), entries.entries.end(), [](const auto& entry) {
            return entry.directory || (entry.name != "owner.lock" && entry.name != current_name) ||
                (entry.name == "owner.lock" && entry.bytes != 0) || entry.bytes > max_record;
        })) { return fail(); }
        const auto bytes = files->read(current_name, max_record);
        if (!bytes.ok() || decode(bytes.bytes, fingerprint, admitted.binding.boot) != *current || !files->check_root().ok()) { return fail(); }
        const auto after = platform(); const auto sampled = window.sample();
        if (!after || after->boot != before->boot || after->active != before->active || !matches(*after, current->phase) || !sampled ||
            !detail::continuous_clock(*began, *sampled, window.suspend_ms)) { return {}; }
        return FileBackendStorageObservation{file_backend_storage_format_version, current->revision, raw_digest(bytes.bytes), unhex<Digest>(fingerprint),
            current->phase, *sampled, window.deadline_ms};
    }
    BackendAction act(const TrialBinding& binding, const Identity& operation, const UpdateWindow& window, bool rollback) {
        if (binding != admitted.binding || !present(operation) || !open(window, false)) { return BackendAction::rejected; }
        const auto target = rollback ? BackendPhase::rollback_pending : BackendPhase::confirmed;
        if (current->phase == target && current->operation == operation && live(window, current->phase)) { return BackendAction::accepted; }
        if ((current->phase != BackendPhase::trial && !(rollback && current->phase == BackendPhase::confirmed)) ||
            (rollback && (!admitted.fallback || current->operation == operation))) { return BackendAction::rejected; }
        auto desired = *current; ++desired.revision; desired.phase = target; desired.operation = operation;
        desired.receipt_boot = rollback ? Identity{} : admitted.binding.boot;
        return save(desired, window, BackendPhase::trial) ? BackendAction::accepted : BackendAction::indeterminate;
    }
    std::unique_ptr<platform::DurableFiles> files;
    LabAdmission admitted;
    LabContextSource platform;
    std::string fingerprint;
    std::optional<Record> current, verified, pending;
    bool known{}, observed_storage{};
};
FileTrialBackend::FileTrialBackend(std::unique_ptr<platform::DurableFiles> f, LabAdmission a, LabContextSource s)
    : impl_(std::make_unique<Impl>(std::move(f), std::move(a), std::move(s))) {}
FileTrialBackend::~FileTrialBackend() = default;
bool FileTrialBackend::open(const UpdateWindow& w, bool provision) { try { return impl_->open(w, provision); } catch (...) { impl_->current.reset(); return false; } }
BackendObservation FileTrialBackend::inspect(const UpdateWindow& w) { try { return impl_->inspect(w); } catch (...) { impl_->current.reset(); return {}; } }
std::optional<FileBackendStorageObservation> FileTrialBackend::inspect_storage(const UpdateWindow& w) {
    try { return impl_->inspect_storage(w); } catch (...) { impl_->current.reset(); return {}; }
}
BackendAction FileTrialBackend::confirm(const TrialBinding& b, const Identity& id, const UpdateWindow& w) { try { return impl_->act(b, id, w, false); } catch (...) { impl_->current.reset(); return BackendAction::indeterminate; } }
BackendAction FileTrialBackend::request_rollback(const TrialBinding& b, const Identity& id, const UpdateWindow& w) { try { return impl_->act(b, id, w, true); } catch (...) { impl_->current.reset(); return BackendAction::indeterminate; } }
BackendAction FileTrialBackend::complete_rollback(const UpdateWindow& window) {
    try {
        if (!impl_->open(window, false)) { return BackendAction::rejected; }
        const auto x = impl_->platform();
        if (!x || !impl_->matches(*x, BackendPhase::rolled_back) || !window.live()) { return BackendAction::rejected; }
        if (impl_->current->phase == BackendPhase::rolled_back) { return BackendAction::accepted; }
        if (impl_->current->phase != BackendPhase::rollback_pending) { return BackendAction::rejected; }
        auto desired = *impl_->current; ++desired.revision; desired.phase = BackendPhase::rolled_back; desired.receipt_boot = x->boot;
        return impl_->save(desired, window, BackendPhase::rolled_back) ? BackendAction::accepted : BackendAction::indeterminate;
    } catch (...) { impl_->current.reset(); return BackendAction::indeterminate; }
}
}
