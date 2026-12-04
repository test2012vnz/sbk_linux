#pragma once
#include <nlohmann/json.hpp>
#include <openssl/evp.h>
#include <array>
#include <sbk_edge/update/development/confirmation_channel.hpp>
#include <algorithm>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace sbk::edge::boot_effect_record {
using Json = nlohmann::json;
enum class Kind { intent, receipt, no_effect };
inline bool hex(std::string_view value, std::size_t size) {
    return value.size() == size && value.find_first_not_of('0') != value.npos &&
        std::all_of(value.begin(), value.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}
inline bool uuid(std::string_view value) {
    if (value.size() != 36) { return false; }
    std::string digits;
    for (std::size_t i = 0; i < value.size(); ++i) {
        if (i == 8 || i == 13 || i == 18 || i == 23) { if (value[i] != '-') { return false; } }
        else { digits += value[i]; }
    }
    return hex(digits, 32);
}
inline void require(bool value) { if (!value) { throw std::runtime_error("LAB record"); } }
inline void exact(const Json& value, std::initializer_list<const char*> fields) {
    require(value.is_object() && value.size() == fields.size()); for (const auto* field : fields) { require(value.contains(field)); }
}
inline std::int64_t integer(const Json& value, std::int64_t maximum) {
    require(value.is_number_integer());
    if (value.is_number_unsigned()) { require(value.get<std::uint64_t>() <= static_cast<std::uint64_t>(maximum)); }
    const auto result = value.get<std::int64_t>(); require(result >= 0 && result <= maximum); return result;
}
inline std::string sha(std::string_view bytes) {
    std::array<unsigned char, 32> raw{}; unsigned count{};
    require(::EVP_Digest(bytes.data(), bytes.size(), raw.data(), &count, ::EVP_sha256(), nullptr) == 1 && count == raw.size());
    constexpr char digits[] = "0123456789abcdef"; std::string out;
    for (auto b : raw) { out += digits[b >> 4U]; out += digits[b & 15U]; } return out;
}
// V4/V5 are health-bound; V5 additionally requires a durable plan before grant.
// These are record checks,
// not authentication or native admission. The Root assembler supplies proof.
inline void confirmation_context(const Json& value) {
    namespace channel = sbk::edge::update::development;
    exact(value.at("context"), {"request", "admission", "native_admission_sha256", "requester", "health_reporter", "health_graph", "health_sequence", "health_sampled_ms", "health_valid_until_ms"});
    const auto& scope = value.at("context");
    const auto request_text = scope.at("request").get<std::string>(), admission_text = scope.at("admission").get<std::string>();
    const auto request = channel::decode_confirmation_request(request_text);
    const auto admission = channel::decode_confirmation_response(admission_text);
    require(request && admission && request->method == channel::ConfirmationMethod::confirm && request->binding &&
        admission->method == channel::ConfirmationMethod::inspect && admission->observation &&
        admission->observation->phase == sbk::edge::update::BackendPhase::trial &&
        request->binding == admission->observation->binding && request->boot == admission->observation->current_boot &&
        channel::encode_confirmation_request(*request) == request_text && channel::encode_confirmation_response(*admission) == admission_text);
    const auto& observed = *admission->observation;
    const auto slot = request->binding->slot;
    require((slot == "A" || slot == "B") && value.at("action") == "rauc-healthy-" + slot);
    auto compact = value.at("boot").get<std::string>(); std::erase(compact, '-');
    const auto to_hex = [](const auto& bytes) { constexpr char digits[] = "0123456789abcdef"; std::string out; for (auto b : bytes) { out += digits[b >> 4U]; out += digits[b & 15U]; } return out; };
    require(compact == to_hex(request->boot) && value.at("operation") == to_hex(request->operation));
    require(hex(scope.at("native_admission_sha256").get<std::string>(), 64) && hex(scope.at("health_reporter").get<std::string>(), 32) && hex(scope.at("health_graph").get<std::string>(), 64));
    constexpr auto limit = std::numeric_limits<std::int64_t>::max() / 4;
    const auto& requester = scope.at("requester"); exact(requester, {"pid", "birth", "uid", "gid"});
    require(integer(requester.at("pid"), INT32_MAX) > 1 && integer(requester.at("birth"), limit) > 0 &&
        integer(requester.at("uid"), INT32_MAX) > 0 && integer(requester.at("gid"), INT32_MAX) > 0 && request->suspend_ms == 5);
    const auto sequence = integer(scope.at("health_sequence"), limit), sampled = integer(scope.at("health_sampled_ms"), limit), until = integer(scope.at("health_valid_until_ms"), limit);
    require(sequence > 0 && sampled >= observed.begin.monotonic_ms && sampled < request->deadline_ms && until > sampled && until > request->issued.monotonic_ms &&
        until - sampled <= observed.policy.max_age_ms && until <= observed.begin.monotonic_ms + observed.policy.deadline_ms &&
        request->issued.monotonic_ms >= observed.begin.monotonic_ms);
    if (value.contains("deadline_ms")) {
        require(value.at("issued_monotonic_ms") == request->issued.monotonic_ms && value.at("issued_boottime_ms") == request->issued.boottime_ms &&
            integer(value.at("deadline_ms"), limit) <= request->deadline_ms && integer(value.at("deadline_ms"), limit) <= until && request->suspend_ms == 5);
    }
}
namespace detail {
inline std::optional<Json> parse_uncached(std::string_view bytes, Kind kind) noexcept {
    try {
        require(kind == Kind::intent || kind == Kind::receipt || kind == Kind::no_effect);
        require(!bytes.empty() && bytes.size() <= 4096 && bytes.find('\0') == bytes.npos);
        std::vector<std::set<std::string>> keys; unsigned events{};
        auto value = Json::parse(bytes, [&](int depth, Json::parse_event_t event, Json& item) {
            require(depth <= 4 && ++events <= 128);
            if (event == Json::parse_event_t::object_start) { keys.emplace_back(); }
            else if (event == Json::parse_event_t::key) { require(!keys.empty() && keys.back().insert(item.get<std::string>()).second); }
            else if (event == Json::parse_event_t::object_end) { keys.pop_back(); }
            return true;
        });
        const auto version = integer(value.at("version"), 5);
        if (kind == Kind::no_effect) {
            if (version == 1) { exact(value, {"format", "version", "operation", "boot", "intent_sha256", "observed_sha256", "outcome",
                "child_quiesced", "no_regrant", "completion_ack_used", "production_admission"}); }
            else { exact(value, {"format", "version", "operation", "boot", "intent_sha256", "observed_sha256", "outcome",
                "child_quiesced", "no_regrant", "completion_ack_used", "production_admission", "observation"}); }
            require((version == 1 || version == 2) && value.at("format") == "sbk.edge.nor-guard-lab-no-effect" &&
                (value.at("outcome") == "unchanged_observed" || (version == 2 && value.at("outcome") == "not_granted")) &&
                hex(value.at("operation").get<std::string>(), 32) && uuid(value.at("boot").get<std::string>()) &&
                hex(value.at("intent_sha256").get<std::string>(), 64) && hex(value.at("observed_sha256").get<std::string>(), 64));
            for (const auto* field : {"child_quiesced", "no_regrant"}) { require(value.at(field).is_boolean() && value.at(field) == true); }
            for (const auto* field : {"completion_ack_used", "production_admission"}) { require(value.at(field).is_boolean() && value.at(field) == false); }
            if (version == 2) {
                const auto& actual = value.at("observation");
                exact(actual, {"boot", "running_slot", "measurement_slot", "image_sha256", "other_sha256", "nor", "plan_sha256"});
                require(uuid(actual.at("boot").get<std::string>()) && (actual.at("running_slot") == "A" || actual.at("running_slot") == "B") &&
                    (actual.at("measurement_slot") == "A" || actual.at("measurement_slot") == "B") &&
                    hex(actual.at("image_sha256").get<std::string>(), 64) && hex(actual.at("other_sha256").get<std::string>(), 64));
                const auto& nor = actual.at("nor");
                exact(nor, {"sector_sha256", "stable_sha256", "source_attempts", "target_attempts"});
                require(nor.at("sector_sha256") == value.at("observed_sha256") && hex(nor.at("sector_sha256").get<std::string>(), 64) &&
                    hex(nor.at("stable_sha256").get<std::string>(), 64));
                (void)integer(nor.at("source_attempts"), 3); (void)integer(nor.at("target_attempts"), 3);
                require(value.at("outcome") == "not_granted" ? actual.at("plan_sha256").is_null() : hex(actual.at("plan_sha256").get<std::string>(), 64));
            }
            return value;
        }
        if (kind == Kind::intent) {
            if (version >= 4) { exact(value, {"format", "version", "action", "operation", "boot", "before", "after", "issued_monotonic_ms", "issued_boottime_ms", "deadline_ms", "production_admission", "context"}); }
            else { exact(value, {"format", "version", "action", "operation", "boot", "before", "after", "issued_monotonic_ms", "issued_boottime_ms", "deadline_ms", "production_admission"}); }
        } else {
            if (version >= 4) { exact(value, {"format", "version", "action", "operation", "boot", "after", "resolved_by_readback", "child_quiesced", "completion_ack_used", "effect_dispatches", "observed_exit", "reconciled", "install_authority", "context"}); }
            else { exact(value, {"format", "version", "action", "operation", "boot", "after", "resolved_by_readback", "child_quiesced", "completion_ack_used", "effect_dispatches", "observed_exit", "reconciled", "install_authority"}); }
        }
        require(value.at("format") == (kind == Kind::intent ? "sbk.edge.nor-guard-lab-intent" : "sbk.edge.nor-guard-lab-receipt"));
        const auto action = value.at("action").get<std::string>();
        require((version == 2 && (action == "order-switch" || action == "recovery-probe" || action == "rauc-primary-A")) ||
            (version == 3 && (action == "rauc-primary-B" || action == "rauc-confirm-B")) ||
            (version >= 4 && (action == "rauc-healthy-A" || action == "rauc-healthy-B")));
        require(hex(value.at("operation").get<std::string>(), 32) && uuid(value.at("boot").get<std::string>()) && hex(value.at("after").get<std::string>(), 64));
        if (kind == Kind::intent) {
            require(hex(value.at("before").get<std::string>(), 64) && value.at("before") != value.at("after") && value.at("production_admission").is_boolean() && value.at("production_admission") == false);
            constexpr auto limit = std::numeric_limits<std::int64_t>::max() / 4;
            const auto mono = integer(value.at("issued_monotonic_ms"), limit), boot = integer(value.at("issued_boottime_ms"), limit), deadline = integer(value.at("deadline_ms"), limit);
            (void)boot; require(deadline > mono && deadline - mono <= 5000);
        } else {
            for (const auto* field : {"resolved_by_readback", "child_quiesced"}) { require(value.at(field).is_boolean() && value.at(field) == true); }
            for (const auto* field : {"completion_ack_used", "install_authority"}) { require(value.at(field).is_boolean() && value.at(field) == false); }
            require(integer(value.at("effect_dispatches"), 1) == 1 && value.at("reconciled").is_boolean());
            if (value.at("reconciled") == true) { require(value.at("observed_exit").is_null()); }
            else { (void)integer(value.at("observed_exit"), 255); }
        }
        if (version >= 4) { confirmation_context(value); }
        return value;
    } catch (...) { return {}; }
}

// Only pure codec validation is memoized. Every caller still reads/checks its
// own file, binding and native deadline. No mutable DOM or file authority lives
// here; a hit parses the exact previously validated bytes into a new value.
class RecordParser {
public:
    static constexpr std::size_t max_entries = 128, max_bytes = 4096;

    std::optional<Json> parse(std::string_view bytes, Kind kind) noexcept {
        try {
            if (bytes.empty() || bytes.size() > max_bytes) { return {}; }
            for (const auto& entry : entries_) {
                if (entry && entry->kind == kind && entry->bytes == bytes) { return Json::parse(bytes); }
            }
            auto value = parse_uncached(bytes, kind);
            if (!value) { return {}; }
            Validated fresh{std::string(bytes), kind};
            auto& destination = entries_[next_];
            const auto replaced = destination ? destination->bytes.size() : 0U;
            destination = std::move(fresh);
            retained_bytes_ = retained_bytes_ - replaced + bytes.size();
            next_ = (next_ + 1U) % max_entries;
            size_ = std::min(size_ + 1U, max_entries);
            return value;
        } catch (...) { return {}; }
    }

    std::size_t size() const { return size_; }
    std::size_t retained_bytes() const { return retained_bytes_; }

private:
    struct Validated { std::string bytes; Kind kind; };
    std::array<std::optional<Validated>, max_entries> entries_{};
    std::size_t next_{}, size_{}, retained_bytes_{};
};
} // namespace detail

inline std::optional<Json> parse(std::string_view bytes, Kind kind) noexcept {
    thread_local detail::RecordParser parser;
    return parser.parse(bytes, kind);
}
inline bool same_operation(const Json& intent, const Json& receipt) noexcept {
    try {
        for (const auto* field : {"version", "action", "operation", "boot", "after"}) { if (intent.at(field) != receipt.at(field)) { return false; } }
        if (intent.at("version") >= 4 && intent.at("context") != receipt.at("context")) { return false; }
        return true;
    } catch (...) { return false; }
}
inline bool same_no_effect(std::string_view intent_bytes, const Json& outcome) noexcept {
    try {
        const auto intent = parse(intent_bytes, Kind::intent);
        return intent && intent->at("version") >= 4 && parse(outcome.dump(), Kind::no_effect) &&
            intent->at("operation") == outcome.at("operation") && intent->at("boot") == outcome.at("boot") &&
            (outcome.at("version") == 2 ? intent->at("version") == 5 : intent->at("before") == outcome.at("observed_sha256")) &&
            outcome.at("intent_sha256") == sha(intent_bytes);
    } catch (...) { return false; }
}

inline Json recovery_receipt(const Json& intent) {
    require(parse(intent.dump(), Kind::intent).has_value());
    Json value{{"format", "sbk.edge.nor-guard-lab-receipt"}, {"version", intent.at("version")}, {"action", intent.at("action")},
        {"operation", intent.at("operation")}, {"boot", intent.at("boot")}, {"after", intent.at("after")},
        {"resolved_by_readback", true}, {"child_quiesced", true}, {"completion_ack_used", false}, {"effect_dispatches", 1},
        {"observed_exit", nullptr}, {"reconciled", true}, {"install_authority", false}};
    if (intent.at("version") >= 4) { value["context"] = intent.at("context"); }
    require(parse(value.dump(), Kind::receipt).has_value());
    return value;
}
}  // namespace sbk::edge::boot_effect_record
