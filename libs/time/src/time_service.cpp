#include <sbk_edge/time/time_service.hpp>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace sbk::edge::time {
namespace {
using Json = nlohmann::json;
bool epoch_valid(std::string_view value) {
    return value.size() == 32 && value != std::string(32, '0') && std::all_of(value.begin(), value.end(),
        [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}
bool range(std::int64_t utc) { return utc >= utc_min_ms && utc < utc_max_ms; }
bool clocks(const Observation& x) {
    constexpr std::int64_t maximum_uptime = 100LL * 366 * 24 * 3600 * 1000;
    return x.clock_ok && x.monotonic_ms >= 0 && x.boottime_ms >= 0 && x.monotonic_ms <= maximum_uptime &&
        x.boottime_ms <= maximum_uptime && x.boottime_ms - x.monotonic_ms >= -2 && range(x.utc_ms);
}
}
bool valid_policy(const Policy& p) noexcept {
    return p.source_max_age_ms >= 1000 && p.source_max_age_ms <= 86400000 && p.holdover_ms >= 0 && p.holdover_ms <= 86400000 &&
        p.stable_ms >= 100 && p.stable_ms <= 60000 && p.jump_ms >= 10 && p.jump_ms <= 60000 && p.suspend_ms >= 1 &&
        p.suspend_ms <= 1000 && p.max_error_ms >= 1 && p.max_error_ms <= 60000 && p.rtc_tolerance_ms >= 1000 &&
        p.rtc_tolerance_ms <= 60000 && p.rtc_boot_valid_ms >= 0 && p.rtc_boot_valid_ms <= 86400000;
}
std::optional<Tracking> parse_chrony_tracking(std::string_view text) noexcept {
    try {
        if (text.empty() || text.size() > 2048 || text.find('\0') != text.npos) { return {}; }
        if (text.back() == '\n') { text.remove_suffix(1); }
        std::array<std::string_view, 14> fields{};
        for (std::size_t i = 0; i < fields.size(); ++i) {
            const auto delimiter = text.find(',');
            if ((i + 1 < fields.size()) != (delimiter != text.npos)) { return {}; }
            fields[i] = text.substr(0, delimiter);
            if (delimiter != text.npos) { text.remove_prefix(delimiter + 1); }
        }
        if (fields[0].size() != 8 || fields[1].empty() || fields[1].size() > 253) { return {}; }
        std::uint32_t reference{};
        const auto parsed = std::from_chars(fields[0].data(), fields[0].data() + fields[0].size(), reference, 16);
        if (parsed.ec != std::errc{} || parsed.ptr != fields[0].data() + fields[0].size()) { return {}; }
        std::array<double, 11> values{};
        for (std::size_t i = 0; i < values.size(); ++i) {
            const auto field = fields[i + 2];
            const auto result = std::from_chars(field.data(), field.data() + field.size(), values[i]);
            if (result.ec != std::errc{} || result.ptr != field.data() + field.size() || !std::isfinite(values[i]) ||
                std::abs(values[i]) > 1e12) { return {}; }
        }
        if (values[0] < 0 || values[0] > 16 || std::trunc(values[0]) != values[0] || values[1] < 0 || values[1] > 5e9 ||
            values[7] < 0 || values[8] < 0 || values[9] < 0 || values[10] < 0) { return {}; }
        const bool leap = fields[13] == "Normal" || fields[13] == "Insert second" || fields[13] == "Delete second";
        if (!leap && fields[13] != "Not synchronised") { return {}; }
        return Tracking{static_cast<std::int64_t>(values[1] * 1000), static_cast<std::uint32_t>(values[0]),
            (std::abs(values[2]) + values[9] + values[8] / 2) * 1000, values[7], leap,
            reference != 0 && reference != 0x7f7f0101U};
    } catch (...) { return {}; }
}
std::string_view state_name(State value) noexcept {
    switch (value) {
    case State::unavailable: return "unavailable";
    case State::unsynchronized: return "unsynchronized";
    case State::acquiring: return "acquiring";
    case State::synchronized: return "synchronized";
    case State::holdover: return "holdover";
    case State::rtc: return "rtc";
    case State::discontinuous: return "discontinuous";
    }
    return "unavailable";
}
Coordinator::Coordinator(Policy policy, std::string epoch) : policy_(policy) {
    if (!valid_policy(policy) || !epoch_valid(epoch)) { throw std::invalid_argument("time_policy_or_epoch"); }
    current_.epoch = std::move(epoch); current_.generation = 1;
}
Snapshot Coordinator::observe(const Observation& observation) {
    if (current_.sequence == UINT64_MAX) { throw std::runtime_error("time_sequence_exhausted"); }
    auto next = current_;
    ++next.sequence;
    next.valid = false; next.utc_ms.reset(); next.state = State::unavailable;
    next.sampled_ms = std::max<std::int64_t>(0, observation.monotonic_ms);
    next.valid_until_ms = next.sampled_ms;
    next.rtc_readable = observation.rtc_utc_ms && range(*observation.rtc_utc_ms);
    next.rtc_voltage_ok = next.rtc_readable && observation.rtc_voltage_ok;
    next.ntp_reachable = observation.ntp.has_value();
    const bool usable = clocks(observation);
    bool discontinuity = false;
    if (usable && previous_) {
        const auto& before = *previous_;
        const auto boot_delta = observation.boottime_ms - before.boottime_ms;
        const auto mono_delta = observation.monotonic_ms - before.monotonic_ms;
        const auto utc_delta = observation.utc_ms - before.utc_ms;
        discontinuity = boot_delta < 0 || mono_delta < 0 || std::abs(boot_delta - mono_delta) > policy_.suspend_ms ||
            std::abs(utc_delta - boot_delta) > policy_.jump_ms;
    }
    if (!usable || discontinuity) {
        trusted_boot_.reset(); reference_utc_.reset(); acquire_boot_.reset();
        next.state = discontinuity ? State::discontinuous : State::unavailable;
        if (usable) { previous_ = observation; } else { previous_.reset(); }
    } else {
        previous_ = observation;
        const auto& ntp = observation.ntp;
        const bool synchronized = ntp && ntp->synchronized && ntp->external && ntp->stratum > 0 && ntp->stratum < 16 &&
            range(ntp->reference_utc_ms) && observation.utc_ms - ntp->reference_utc_ms >= -1000 &&
            observation.utc_ms - ntp->reference_utc_ms <= policy_.source_max_age_ms && std::isfinite(ntp->error_ms) &&
            ntp->error_ms >= 0 && ntp->error_ms <= static_cast<double>(policy_.max_error_ms) &&
            std::isfinite(ntp->skew_ppm) && ntp->skew_ppm >= 0 && ntp->skew_ppm <= 1e6 && observation.kernel_synchronized;
        State source = State::unsynchronized;
        if (synchronized) {
            source = State::synchronized;
        } else if (trusted_boot_ && observation.boottime_ms >= *trusted_boot_ &&
                   observation.boottime_ms - *trusted_boot_ <= policy_.holdover_ms &&
                   trusted_error_ms_ + static_cast<double>(observation.boottime_ms - *trusted_boot_) * trusted_skew_ppm_ / 1e6 <=
                       static_cast<double>(policy_.max_error_ms)) {
            source = State::holdover;
        } else if (!trusted_boot_ && policy_.trust_rtc && next.rtc_voltage_ok &&
                   std::abs(observation.utc_ms - *observation.rtc_utc_ms) <= policy_.rtc_tolerance_ms) {
            if (!rtc_boot_) { rtc_boot_ = observation.boottime_ms; }
            if (observation.boottime_ms >= *rtc_boot_ && observation.boottime_ms - *rtc_boot_ <= policy_.rtc_boot_valid_ms) { source = State::rtc; }
        }
        if (source == State::synchronized || source == State::rtc) {
            if (!acquire_boot_ || acquire_source_ != source) { acquire_boot_ = observation.boottime_ms; acquire_source_ = source; }
            next.state = observation.boottime_ms - *acquire_boot_ >= policy_.stable_ms ? source : State::acquiring;
        } else { acquire_boot_.reset(); next.state = source; }
        // Acquisition alone must never authorize holdover. Anchor only an accepted source.
        if (next.state == State::synchronized && (!reference_utc_ || *reference_utc_ != ntp->reference_utc_ms)) {
            const auto age = std::max<std::int64_t>(0, observation.utc_ms - ntp->reference_utc_ms);
            trusted_boot_ = observation.boottime_ms - age; reference_utc_ = ntp->reference_utc_ms;
            trusted_error_ms_ = ntp->error_ms;
            trusted_skew_ppm_ = std::max(100.0, ntp->skew_ppm);
        }
        next.valid = next.state == State::synchronized || next.state == State::holdover || next.state == State::rtc;
        if (next.valid) { next.utc_ms = observation.utc_ms; next.valid_until_ms = next.sampled_ms + 1500; }
    }
    if (next.state != current_.state || next.valid != current_.valid || discontinuity) {
        if (next.generation == UINT64_MAX) { throw std::runtime_error("time_generation_exhausted"); }
        ++next.generation;
    }
    current_ = next;
    return next;
}
std::string encode_snapshot(const Snapshot& s) {
    return Json{{"schema_version", 1}, {"epoch", s.epoch}, {"generation", s.generation}, {"sequence", s.sequence},
        {"state", static_cast<int>(s.state)}, {"sampled_ms", s.sampled_ms}, {"valid_until_ms", s.valid_until_ms},
        {"utc_ms", s.utc_ms ? Json(*s.utc_ms) : Json(nullptr)}, {"valid", s.valid}, {"rtc_readable", s.rtc_readable},
        {"rtc_voltage_ok", s.rtc_voltage_ok}, {"ntp_reachable", s.ntp_reachable}}.dump();
}
std::optional<Snapshot> decode_snapshot(std::string_view text) noexcept {
    try {
        if (text.empty() || text.size() > 2048) { return {}; }
        const auto x = Json::parse(text);
        if (!x.is_object() || x.size() > 20 || !x.at("schema_version").is_number_integer() || x.at("schema_version") != 1 ||
            !x.at("state").is_number_integer() || x.at("state") < 1 || x.at("state") > 7) { return {}; }
        for (const auto* key : {"generation", "sequence", "state", "sampled_ms", "valid_until_ms"}) {
            if (!x.at(key).is_number_integer() || x.at(key) < 0 || x.at(key) > INT64_MAX) { return {}; }
        }
        for (const auto* key : {"valid", "rtc_readable", "rtc_voltage_ok", "ntp_reachable"}) { if (!x.at(key).is_boolean()) { return {}; } }
        Snapshot s{x.at("epoch").get<std::string>(), x.at("generation").get<std::uint64_t>(), x.at("sequence").get<std::uint64_t>(),
            static_cast<State>(x.at("state").get<int>()), x.at("sampled_ms").get<std::int64_t>(), x.at("valid_until_ms").get<std::int64_t>(), {},
            x.at("valid").get<bool>(), x.at("rtc_readable").get<bool>(), x.at("rtc_voltage_ok").get<bool>(), x.at("ntp_reachable").get<bool>()};
        if (!x.at("utc_ms").is_null()) {
            if (!x.at("utc_ms").is_number_integer() || x.at("utc_ms") < utc_min_ms || x.at("utc_ms") >= utc_max_ms) { return {}; }
            s.utc_ms = x.at("utc_ms").get<std::int64_t>();
        }
        const auto state = static_cast<int>(s.state);
        if (!epoch_valid(s.epoch) || !s.generation || !s.sequence || state < 1 || state > 7 || s.sampled_ms > INT64_MAX - 1500 ||
            s.valid_until_ms < s.sampled_ms || s.valid_until_ms - s.sampled_ms > 1500 || s.valid != s.utc_ms.has_value() ||
            s.valid != (s.state == State::synchronized || s.state == State::holdover || s.state == State::rtc) ||
            (s.valid && s.valid_until_ms == s.sampled_ms)) { return {}; }
        return s;
    } catch (...) { return {}; }
}
std::optional<std::uint64_t> project_utc(const Snapshot& s, std::int64_t now) noexcept {
    if (!s.valid || !s.utc_ms || !range(*s.utc_ms) || s.sampled_ms < 0 || now < 0 ||
        now < s.sampled_ms || now >= s.valid_until_ms || s.valid_until_ms - s.sampled_ms > 1500) { return {}; }
    const auto delta = now - s.sampled_ms;
    if (delta < 0 || delta > 1500 || *s.utc_ms >= utc_max_ms - delta) { return {}; }
    return static_cast<std::uint64_t>(*s.utc_ms + delta);
}
}  // namespace sbk::edge::time
