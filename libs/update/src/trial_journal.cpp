#include <sbk_edge/update/trial_journal.hpp>
#include <sbk_edge/update/backend.hpp>
#include "clock_support.hpp"
#include <nlohmann/json.hpp>
#include <openssl/evp.h>
#include <algorithm>
#include <charconv>
#include <initializer_list>
#include <limits>
#include <new>
#include <set>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>

namespace sbk::edge::update {
namespace {
using Json = nlohmann::json;
using platform::FileError;
using State = TrialJournalState;
using Outcome = TrialJournalOutcome;
constexpr std::string_view current_name = "trial-state.json", temporary_name = "trial-state.next";
struct Failure { Outcome outcome; FileError error; std::optional<State> fence; };
[[noreturn]] void fail(Outcome outcome, FileError error, std::optional<State> fence = {}) { throw Failure{outcome, error, fence}; }
void file_ok(platform::FileResult value) {
    if (!value.ok()) { fail(value.error == FileError::limit || value.error == FileError::no_space ? Outcome::capacity : Outcome::io_failed,
        value.error, value.error == FileError::unsafe ? State::recovery_required : State::reconcile_required); }
}
void exact(const Json& value, std::initializer_list<std::string_view> fields) {
    if (!value.is_object() || value.size() != fields.size() ||
        !std::all_of(fields.begin(), fields.end(), [&](auto field) { return value.contains(field); })) { throw std::invalid_argument("trial_record_fields"); }
}
template<class Bytes> std::string hex(const Bytes& bytes) {
    constexpr char digits[] = "0123456789abcdef";
    std::string out(bytes.size() * 2, '0');
    for (std::size_t i = 0; i < bytes.size(); ++i) { out[i * 2] = digits[bytes[i] >> 4U]; out[i * 2 + 1] = digits[bytes[i] & 15U]; }
    return out;
}
template<class Bytes> Bytes unhex(const Json& value) {
    if (!value.is_string()) { throw std::invalid_argument("trial_hex_type"); }
    const auto& text = value.get_ref<const std::string&>();
    Bytes bytes{};
    if (text.size() != bytes.size() * 2) { throw std::invalid_argument("trial_hex_size"); }
    const auto nibble = [](char c) -> unsigned {
        if (c >= '0' && c <= '9') { return static_cast<unsigned>(c - '0'); }
        if (c >= 'a' && c <= 'f') { return static_cast<unsigned>(c - 'a' + 10); }
        throw std::invalid_argument("trial_hex_digit");
    };
    for (std::size_t i = 0; i < bytes.size(); ++i) { bytes[i] = static_cast<std::uint8_t>(nibble(text[i * 2]) * 16U + nibble(text[i * 2 + 1])); }
    return bytes;
}
std::int64_t integer(const Json& x, std::int64_t high = INT64_MAX) {
    if (!x.is_number_integer() || x < 0 || x > high) { throw std::invalid_argument("trial_integer"); }
    return x.get<std::int64_t>();
}
bool valid(const TrialJournalSnapshot& x) {
    if (!x.trial) { return x.revision == 0; }
    if (!x.revision || x.trial->binding.slot.size() > 32) { return false; }
    const auto& t = *x.trial;
    const auto phase = static_cast<int>(t.phase);
    const bool operation = std::any_of(t.operation.begin(), t.operation.end(), [](auto byte) { return byte != 0; });
    if (phase < 1 || phase > 5 || operation != (t.phase != TrialPhase::trial)) { return false; }
    try { const TrialHealthGate gate(t.binding, t.policy, t.begin); }
    catch (const std::invalid_argument&) { return false; }
    return true;
}
Json payload(const TrialJournalSnapshot& x) {
    Json out{{"revision", std::to_string(x.revision)}, {"trial", nullptr}};
    if (x.trial) {
        const auto& t = *x.trial; const auto& b = t.binding; const auto& p = t.policy;
        out["trial"] = {{"binding", {{"job", hex(b.job)}, {"boot", hex(b.boot)}, {"release", hex(b.release)}, {"hardware", hex(b.hardware)},
                {"config", hex(b.config)}, {"data", hex(b.data)}, {"attempt", b.attempt}, {"slot", b.slot}}},
            {"policy", {{"probation_ms", p.probation_ms}, {"deadline_ms", p.deadline_ms}, {"max_age_ms", p.max_age_ms},
                {"max_gap_ms", p.max_gap_ms}, {"suspend_ms", p.suspend_ms}, {"require_time", p.require_time}}},
            {"begin", {{"monotonic_ms", t.begin.monotonic_ms}, {"boottime_ms", t.begin.boottime_ms}}},
            {"phase", static_cast<int>(t.phase)}, {"operation", hex(t.operation)}};
    }
    return out;
}
Digest raw_digest(std::string_view bytes) {
    Digest out{}; unsigned count{};
    if (::EVP_Digest(bytes.data(), bytes.size(), out.data(), &count, EVP_sha256(), nullptr) != 1 || count != out.size()) {
        fail(Outcome::io_failed, FileError::io);
    }
    return out;
}
std::string digest(const Json& value) { return hex(raw_digest(value.dump())); }
std::string encode(const TrialJournalSnapshot& x) {
    const auto data = payload(x);
    return Json{{"format", "sbk.edge.ota-trial"}, {"format_version", trial_journal_format_version}, {"payload", data}, {"sha256", digest(data)}}.dump();
}
TrialJournalSnapshot decode(std::string_view text) {
    try {
        std::vector<std::set<std::string>> keys;
        const auto x = Json::parse(text, [&](int depth, Json::parse_event_t event, Json& value) {
            if (depth > 8) { throw std::invalid_argument("trial_json_depth"); }
            if (event == Json::parse_event_t::object_start) { keys.emplace_back(); }
            if (event == Json::parse_event_t::key && (keys.empty() || !keys.back().insert(value.get<std::string>()).second)) {
                throw std::invalid_argument("trial_duplicate_key");
            }
            if (event == Json::parse_event_t::object_end) { keys.pop_back(); }
            return true;
        });
        exact(x, {"format", "format_version", "payload", "sha256"});
        if (x.at("format") != "sbk.edge.ota-trial" || integer(x.at("format_version")) != trial_journal_format_version) {
            fail(Outcome::recovery_required, FileError::unsupported, State::recovery_required);
        }
        const auto& data = x.at("payload"); exact(data, {"revision", "trial"});
        const auto& revision = data.at("revision").get_ref<const std::string&>();
        TrialJournalSnapshot out;
        const auto number = std::from_chars(revision.data(), revision.data() + revision.size(), out.revision);
        if (number.ec != std::errc{} || number.ptr != revision.data() + revision.size() || std::to_string(out.revision) != revision) {
            throw std::invalid_argument("trial_revision");
        }
        if (!data.at("trial").is_null()) {
            const auto& t = data.at("trial"); exact(t, {"binding", "policy", "begin", "phase", "operation"});
            const auto& b = t.at("binding"); exact(b, {"job", "boot", "release", "hardware", "config", "data", "attempt", "slot"});
            const auto& p = t.at("policy"); exact(p, {"probation_ms", "deadline_ms", "max_age_ms", "max_gap_ms", "suspend_ms", "require_time"});
            const auto& begin = t.at("begin"); exact(begin, {"monotonic_ms", "boottime_ms"});
            if (!p.at("require_time").is_boolean()) { throw std::invalid_argument("trial_time_policy"); }
            out.trial = TrialRecord{{unhex<Identity>(b.at("job")), unhex<Identity>(b.at("boot")), unhex<Digest>(b.at("release")),
                    unhex<Digest>(b.at("hardware")), unhex<Digest>(b.at("config")), unhex<Digest>(b.at("data")),
                    static_cast<std::uint32_t>(integer(b.at("attempt"), 32)), b.at("slot").get<std::string>()},
                {integer(p.at("probation_ms")), integer(p.at("deadline_ms")), integer(p.at("max_age_ms")),
                    integer(p.at("max_gap_ms")), integer(p.at("suspend_ms")), p.at("require_time").get<bool>()},
                {integer(begin.at("monotonic_ms")), integer(begin.at("boottime_ms"))},
                static_cast<TrialPhase>(integer(t.at("phase"), 5)), unhex<Identity>(t.at("operation"))};
        }
        if (!valid(out) || x.at("sha256") != digest(data)) { throw std::invalid_argument("trial_record_integrity"); }
        return out;
    } catch (const Failure&) { throw; }
    catch (const std::bad_alloc&) { throw; }
    catch (const std::exception&) { fail(Outcome::recovery_required, FileError::unsafe, State::recovery_required); }
}
bool terminal(TrialPhase phase) { return phase == TrialPhase::confirmed || phase == TrialPhase::rolled_back; }
bool transition_allowed(const TrialRecord& from, TrialPhase to, const Identity& operation) {
    if (from.phase == to) { return from.operation == operation; }
    if (to == TrialPhase::confirm_intent) { return from.phase == TrialPhase::trial; }
    if (to == TrialPhase::confirmed) { return from.phase == TrialPhase::confirm_intent && from.operation == operation; }
    if (to == TrialPhase::rollback_intent) { return from.phase != TrialPhase::rollback_intent && from.phase != TrialPhase::rolled_back && from.operation != operation; }
    return to == TrialPhase::rolled_back && from.phase == TrialPhase::rollback_intent && from.operation == operation;
}
}
class TrialJournal::Impl {
public:
    Impl(std::unique_ptr<platform::DurableFiles> value, TrialJournalLimits bounds) : files(std::move(value)), limits(bounds) {
        if (!files || limits.free_space_floor_bytes > UINT64_MAX - trial_journal_record_max_bytes) { throw std::invalid_argument("trial_journal_limits"); }
    }
    TrialJournalResult result(Outcome out, FileError error = FileError::none) const { return {out, error, state == State::ready ? current : nullptr}; }
    template<class Fn> TrialJournalResult guarded(Fn fn) {
        touched = false; publishing = false;
        try { return fn(); }
        catch (const Failure& f) {
            if (touched || publishing || f.fence) { state = f.fence.value_or(State::reconcile_required); current.reset(); }
            if (publishing) { state = State::reconcile_required; }
            return result(publishing ? Outcome::commit_indeterminate : f.outcome, f.error);
        } catch (...) {
            state = State::reconcile_required; current.reset();
            return result(publishing ? Outcome::commit_indeterminate : Outcome::io_failed, FileError::io);
        }
    }
    struct Shape { bool current{}, temporary{}; };
    Shape shape() {
        file_ok(files->check_root());
        const auto entries = files->list("", 3);
        if (!entries.ok()) { fail(Outcome::recovery_required, entries.error, State::recovery_required); }
        Shape found;
        for (const auto& entry : entries.entries) {
            if (entry.directory || entry.bytes > trial_journal_record_max_bytes ||
                (entry.name != "owner.lock" && entry.name != current_name && entry.name != temporary_name) ||
                (entry.name == "owner.lock" && entry.bytes != 0)) { fail(Outcome::recovery_required, FileError::unsafe, State::recovery_required); }
            if (entry.name == current_name) { found.current = true; }
            if (entry.name == temporary_name) { found.temporary = true; }
        }
        return found;
    }
    TrialJournalSnapshot read(std::string_view name, Digest* raw_sha256 = nullptr) {
        const auto bytes = files->read(name, trial_journal_record_max_bytes);
        file_ok(bytes);
        auto value = decode(bytes.bytes);
        if (raw_sha256) { *raw_sha256 = raw_digest(bytes.bytes); }
        return value;
    }
    TrialJournalResult open() { return guarded([&] {
        current.reset(); state = State::closed;
        const auto found = shape();
        if (!found.current) {
            if (verified) { fail(Outcome::recovery_required, FileError::missing, State::recovery_required); }
            if (found.temporary) {
                const auto orphan = read(temporary_name);
                if (orphan.trial || orphan.revision != 0) { fail(Outcome::recovery_required, FileError::missing, State::recovery_required); }
                touched = true; file_ok(files->remove_file(temporary_name)); file_ok(files->sync_directory(""));
            }
            file_ok(files->check_root());
            baseline_known = true; pending.reset(); state = State::uninitialized;
            return result(Outcome::empty);
        }
        const auto loaded = std::make_shared<const TrialJournalSnapshot>(read(current_name));
        // A live owner may reconcile only its last durable value or the exact
        // target of its interrupted publication, never a valid older/foreign file.
        if (baseline_known && !(verified && *loaded == *verified) && !(pending && *loaded == *pending)) {
            fail(Outcome::recovery_required, FileError::unsafe, State::recovery_required);
        }
        file_ok(files->sync_directory(""));
        if (found.temporary) { touched = true; file_ok(files->remove_file(temporary_name)); file_ok(files->sync_directory("")); }
        file_ok(files->check_root());
        current = loaded; verified = loaded; pending.reset(); baseline_known = true; state = State::ready;
        return result(Outcome::loaded);
    }); }
    void verify_base(Digest* raw_sha256 = nullptr) {
        const auto found = shape();
        if (found.temporary) { fail(Outcome::io_failed, FileError::exists, State::reconcile_required); }
        if (current) {
            if (!found.current || read(current_name, raw_sha256) != *current) { fail(Outcome::recovery_required, FileError::unsafe, State::recovery_required); }
        } else if (found.current) { fail(Outcome::conflict, FileError::exists, State::reconcile_required); }
    }
    TrialJournalInspection inspect(const TrialJournalSnapshot& expected, const UpdateWindow& window) {
        std::optional<TrialJournalObservation> observation;
        const auto checked = guarded([&] {
            const auto began = window.sample();
            if (!began || window.deadline_ms - window.issued.monotonic_ms > trial_journal_inspection_max_ms) { return result(Outcome::window_closed); }
            if (state != State::ready || !current) { return result(Outcome::not_open); }
            if (*current != expected) { return result(Outcome::conflict); }
            Digest raw{}; verify_base(&raw); file_ok(files->check_root());
            const auto sampled = window.sample();
            if (!sampled || !detail::continuous_clock(*began, *sampled, window.suspend_ms)) { return result(Outcome::window_closed); }
            observation = TrialJournalObservation{trial_journal_format_version, raw, current, *sampled, window.deadline_ms};
            return result(Outcome::loaded);
        });
        return {checked.outcome, checked.file_error, std::move(observation)};
    }
    TrialJournalResult save(const TrialJournalSnapshot* expected, TrialJournalSnapshot desired) {
        if (!valid(desired)) { return result(Outcome::invalid_input); }
        if (state != State::ready && state != State::uninitialized) { return result(Outcome::not_open); }
        if (current && *current == desired) { verify_base(); return result(Outcome::no_change); }
        if (expected ? (!current || *current != *expected) : current != nullptr) { return result(Outcome::conflict); }
        verify_base();
        const auto planned = std::make_shared<const TrialJournalSnapshot>(std::move(desired));
        const auto bytes = encode(*planned);
        if (bytes.size() > trial_journal_record_max_bytes) { return result(Outcome::invalid_input); }
        const auto available = files->space(); file_ok(available);
        if (available.available_bytes < limits.free_space_floor_bytes + bytes.size()) { return result(Outcome::capacity, FileError::no_space); }
        touched = true;
        file_ok(files->write_new(temporary_name, bytes));
        pending = planned;
        publishing = true;
        file_ok(files->replace_file(temporary_name, current_name));
        file_ok(files->sync_directory("")); file_ok(files->check_root());
        current = planned; verified = planned; pending.reset(); baseline_known = true; state = State::ready;
        return result(Outcome::saved);
    }
    TrialJournalResult initialize() { return guarded([&] { return save(nullptr, {}); }); }
    TrialJournalResult begin(const TrialJournalSnapshot& expected, TrialBinding binding, TrialPolicy policy, ClockPair origin) { return guarded([&] {
        if (state != State::ready) { return result(Outcome::not_open); }
        if (!valid(expected)) { return result(Outcome::invalid_input); }
        TrialJournalSnapshot desired{expected.revision, TrialRecord{std::move(binding), policy, origin, TrialPhase::trial, {}}};
        if (expected.trial && !terminal(expected.trial->phase)) {
            if (*expected.trial != *desired.trial) { return result(Outcome::busy); }
        } else {
            if (expected.trial && expected.trial->binding.job == desired.trial->binding.job) { return result(Outcome::conflict); }
            if (desired.revision == UINT64_MAX) { return result(Outcome::revision_exhausted); }
            ++desired.revision;
        }
        return save(&expected, std::move(desired));
    }); }
    TrialJournalResult transition(const TrialJournalSnapshot& expected, TrialPhase target, Identity operation) { return guarded([&] {
        if (state != State::ready) { return result(Outcome::not_open); }
        if (!expected.trial || !valid(expected) || !transition_allowed(*expected.trial, target, operation)) { return result(Outcome::invalid_input); }
        auto desired = expected;
        if (expected.trial->phase != target) {
            if (desired.revision == UINT64_MAX) { return result(Outcome::revision_exhausted); }
            ++desired.revision;
        }
        desired.trial->phase = target; desired.trial->operation = operation;
        return save(&expected, std::move(desired));
    }); }
    TrialJournalResult next_attempt(const TrialJournalSnapshot& expected, TrialBinding binding, ClockPair origin) { return guarded([&] {
        if (state != State::ready) { return result(Outcome::not_open); }
        if (!valid(expected) || !expected.trial ||
            (expected.trial->phase != TrialPhase::trial && expected.trial->phase != TrialPhase::confirm_intent)) { return result(Outcome::invalid_input); }
        const auto& old = *expected.trial;
        if (old.phase == TrialPhase::trial && old.binding == binding && old.begin == origin) { return save(&expected, expected); }
        auto identity = binding;
        identity.boot = old.binding.boot; identity.attempt = old.binding.attempt;
        if (identity != old.binding || binding.boot == old.binding.boot || old.binding.attempt >= 32 ||
            binding.attempt != old.binding.attempt + 1) { return result(Outcome::invalid_input); }
        if (expected.revision == UINT64_MAX) { return result(Outcome::revision_exhausted); }
        return save(&expected, {expected.revision + 1, TrialRecord{std::move(binding), old.policy, origin, TrialPhase::trial, {}}});
    }); }
    std::unique_ptr<platform::DurableFiles> files;
    TrialJournalLimits limits;
    State state{State::closed};
    std::shared_ptr<const TrialJournalSnapshot> current;
    std::shared_ptr<const TrialJournalSnapshot> verified, pending;
    bool baseline_known{};
    bool touched{}, publishing{};
};
TrialJournal::TrialJournal(std::unique_ptr<platform::DurableFiles> files, TrialJournalLimits limits) : impl_(std::make_unique<Impl>(std::move(files), limits)) {}
TrialJournal::~TrialJournal() = default;
TrialJournalResult TrialJournal::open() { return impl_->open(); }
TrialJournalResult TrialJournal::reconcile() { return impl_->open(); }
TrialJournalResult TrialJournal::initialize() { return impl_->initialize(); }
TrialJournalResult TrialJournal::begin(const TrialJournalSnapshot& expected, TrialBinding binding, TrialPolicy policy, ClockPair origin) {
    return impl_->begin(expected, std::move(binding), policy, origin);
}
TrialJournalResult TrialJournal::transition(const TrialJournalSnapshot& expected, TrialPhase target, Identity operation) { return impl_->transition(expected, target, operation); }
TrialJournalResult TrialJournal::next_attempt(const TrialJournalSnapshot& expected, TrialBinding binding, ClockPair origin) {
    return impl_->next_attempt(expected, std::move(binding), origin);
}
TrialJournalState TrialJournal::state() const noexcept { return impl_->state; }
TrialJournalInspection TrialJournal::inspect(const TrialJournalSnapshot& expected, const UpdateWindow& window) { return impl_->inspect(expected, window); }
std::shared_ptr<const TrialJournalSnapshot> TrialJournal::current() const noexcept { return impl_->state == State::ready ? impl_->current : nullptr; }
}
