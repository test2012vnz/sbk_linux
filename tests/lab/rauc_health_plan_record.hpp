#pragma once

#include "rauc_last_good_record.hpp"
#include "rauc_fallback_record.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace sbk::edge::rauc_health_plan_record {
namespace good = rauc_last_good_record;
namespace install = rauc_install_record;
namespace record = boot_effect_record;
using install::Json;
using install::NorStamp;
using install::Slot;
inline constexpr std::string_view format = "sbk.edge.qemu.health-plan";

struct Plan {
    NorStamp before;
    good::Record expected;
    bool operator==(const Plan&) const = default;
};

// Deterministic bytes for a receipt resolved by readback, never an assertion
// that a child ran or that readback has already happened.
inline std::string expected_receipt(std::string_view intent_bytes) {
    const auto intent = record::parse(intent_bytes, record::Kind::intent);
    record::require(intent && intent->at("version") >= 4);
    const auto bytes = record::recovery_receipt(*intent).dump() + '\n';
    record::require(record::parse(bytes, record::Kind::receipt).has_value());
    return bytes;
}

inline bool valid(const Plan& plan) {
    return good::valid(plan.expected) && rauc_disarm_record::valid_observation(plan.before) &&
           plan.before.sector_sha256 != plan.expected.nor.sector_sha256 &&
           plan.before.target_attempts == plan.expected.nor.target_attempts;
}

inline std::string encode(const Plan& plan) {
    record::require(valid(plan));
    return Json{{"format", format}, {"version", 1}, {"before", install::nor_json(plan.before)},
                {"expected_last_good", Json::parse(good::encode(plan.expected))}}.dump() + '\n';
}

inline std::optional<Plan> decode(std::string_view bytes) noexcept {
    try {
        const auto wire = install::parse_json(bytes);
        record::exact(wire, {"format", "version", "before", "expected_last_good"});
        record::require(wire.at("format") == format && record::integer(wire.at("version"), 1) == 1);
        const auto expected = good::decode(wire.at("expected_last_good").dump());
        if (!expected) { return {}; }
        Plan out{install::read_nor(wire.at("before")), *expected};
        if (valid(out)) { return out; }
    } catch (...) {}
    return {};
}

inline Plan make(good::Evidence evidence, Slot running, const NorStamp& before, const NorStamp& after,
                 std::uint32_t revision, std::string previous_sha256) {
    const auto receipt = expected_receipt(evidence.health_intent);
    evidence.health_receipt = receipt;
    const auto intent = record::parse(evidence.health_intent, record::Kind::intent);
    record::require(intent && intent->at("before") == before.sector_sha256);
    Plan plan{before, good::make(evidence, running, after, revision, std::move(previous_sha256))};
    record::require(valid(plan));
    return plan;
}

inline bool bound(const Plan& plan, good::Evidence evidence) {
    try { return valid(plan) && make(evidence, plan.expected.running, plan.before, plan.expected.nor,
                                   plan.expected.revision, plan.expected.previous_sha256) == plan; }
    catch (...) { return false; }
}

// A role change is a separate, fully bound observation. Merely changing the
// expected running slot cannot extend the old same-slot predecessor rule.
inline bool follows(const Plan& plan, std::string_view previous_bytes, std::string_view health_intent,
                    const std::optional<rauc_fallback_record::Record>& observation = {},
                    const rauc_fallback_record::Evidence& reference = {}) {
    try {
        const auto previous = good::decode(previous_bytes);
        if (!valid(plan) || !previous || previous->generation != plan.expected.generation ||
            previous->revision == UINT32_MAX || previous->revision + 1U != plan.expected.revision ||
            record::sha(previous_bytes) != plan.expected.previous_sha256 || previous->boot == plan.expected.boot) { return false; }
        if (!observation) { return previous->running == plan.expected.running; }
        const auto receipt = expected_receipt(health_intent);
        return previous_bytes == reference.previous_good && plan.before == observation->before &&
            rauc_fallback_record::permits_last_good(*observation, reference, plan.expected,
                {reference.previous_health.install_intent, reference.previous_health.install_receipt,
                 reference.previous_health.activation_intent, health_intent, receipt});
    } catch (...) { return false; }
}

enum class Readback { unresolved, confirmed, historical_confirmed, no_effect };
struct Observation {
    std::string boot;
    Slot running;
    // Images and counter roles are relative to the planned slot, even when
    // the actual root fell back to the opposite slot before any health effect.
    std::string image_sha256, other_sha256;
    NorStamp preimage;
    std::optional<NorStamp> confirmed;
    std::string marker_operation{}, marker_boot{};
    // Native measurement restores only the other counter after actual fallback.
    // This cannot be used as current-boot health or as another effect grant.
    std::optional<NorStamp> historical_confirmed{};
};

inline Readback classify(const Plan& plan, const Observation& observed, bool child_quiesced) {
    if (!child_quiesced || !valid(plan) || !record::uuid(observed.boot) || !install::valid_slot(observed.running) ||
        observed.image_sha256 != plan.expected.source_sha256 || observed.other_sha256 != plan.expected.other_sha256 ||
        !rauc_disarm_record::valid_observation(observed.preimage)) { return Readback::unresolved; }
    if (observed.running == plan.expected.running && observed.confirmed && observed.confirmed->sector_sha256 == observed.preimage.sector_sha256 &&
        observed.confirmed->source_attempts == observed.preimage.source_attempts && observed.confirmed->target_attempts == observed.preimage.target_attempts &&
        good::matches_boot(plan.expected, observed.boot, observed.running, *observed.confirmed)) { return Readback::confirmed; }
    if (observed.historical_confirmed && observed.boot != plan.expected.boot && observed.running != plan.expected.running &&
        observed.marker_operation == plan.expected.operation && observed.marker_boot == plan.expected.boot &&
        observed.preimage.source_attempts == 0 && observed.preimage.target_attempts < plan.expected.nor.target_attempts) {
        const auto& restored = *observed.historical_confirmed;
        if (rauc_disarm_record::valid_observation(restored) && restored.sector_sha256 == observed.preimage.sector_sha256 &&
            restored.source_attempts == observed.preimage.source_attempts && restored.target_attempts == observed.preimage.target_attempts &&
            restored.stable_sha256 == plan.expected.nor.stable_sha256) { return Readback::historical_confirmed; }
    }
    const auto& before = plan.before;
    const auto& actual = observed.preimage;
    if (observed.boot == plan.expected.boot) { return observed.running == plan.expected.running && before == actual ? Readback::no_effect : Readback::unresolved; }
    return before.stable_sha256 == actual.stable_sha256 && before.sector_sha256 != actual.sector_sha256 &&
        actual.source_attempts <= before.source_attempts && actual.target_attempts <= before.target_attempts &&
        (observed.running == plan.expected.running ? actual.source_attempts < before.source_attempts : actual.target_attempts < before.target_attempts) ?
        Readback::no_effect : Readback::unresolved;
}

struct Resolution {
    std::string receipt;
    good::Record last_good;
};

inline bool matches_completed(const Plan& plan, good::Record proof) {
    proof.health_receipt_sha256 = plan.expected.health_receipt_sha256;
    return valid(plan) && proof == plan.expected;
}

inline Json observation_json(const Observation& observed, Slot measurement, const std::optional<std::string>& plan_sha256) {
    return {{"boot", observed.boot}, {"running_slot", install::slot_name(observed.running)}, {"image_sha256", observed.image_sha256},
            {"measurement_slot", install::slot_name(measurement)},
            {"other_sha256", observed.other_sha256}, {"nor", install::nor_json(observed.preimage)},
            {"plan_sha256", plan_sha256 ? Json(*plan_sha256) : Json(nullptr)}};
}

inline Observation read_observation(const Json& actual) {
    return {actual.at("boot").get<std::string>(), install::read_slot(actual.at("running_slot")),
        actual.at("image_sha256").get<std::string>(), actual.at("other_sha256").get<std::string>(), install::read_nor(actual.at("nor")), {}, {}, {}};
}

inline Json no_effect(std::string_view intent_bytes, const std::optional<Plan>& plan,
                      const Observation& actual, bool child_quiesced) {
    const auto intent = record::parse(intent_bytes, record::Kind::intent);
    record::require(intent && intent->at("version") == 5 && child_quiesced);
    if (plan) { record::require(classify(*plan, actual, true) == Readback::no_effect); }
    else {
        record::require(actual.marker_operation != intent->at("operation").get<std::string>() &&
                        actual.preimage.sector_sha256 != intent->at("after").get<std::string>());
    }
    Json value{{"format", "sbk.edge.nor-guard-lab-no-effect"}, {"version", 2}, {"operation", intent->at("operation")},
        {"boot", intent->at("boot")}, {"intent_sha256", record::sha(intent_bytes)}, {"observed_sha256", actual.preimage.sector_sha256},
        {"outcome", plan ? "unchanged_observed" : "not_granted"}, {"child_quiesced", true}, {"no_regrant", true},
        {"completion_ack_used", false}, {"production_admission", false},
        {"observation", observation_json(actual, intent->at("action") == "rauc-healthy-A" ? Slot::a : Slot::b,
            plan ? std::optional(record::sha(encode(*plan))) : std::nullopt)}};
    record::require(record::same_no_effect(intent_bytes, value));
    return value;
}

inline bool matches_no_effect(std::string_view intent, const std::optional<Plan>& plan, const Json& terminal) {
    try {
        const auto parsed = record::parse(intent, record::Kind::intent);
        if (!parsed || !record::same_no_effect(intent, terminal) || terminal.at("version") != 2 ||
            parsed->at("action") != "rauc-healthy-" + terminal.at("observation").at("measurement_slot").get<std::string>()) { return false; }
        if (!plan) { return terminal.at("outcome") == "not_granted" && terminal.at("observation").at("plan_sha256").is_null(); }
        return terminal.at("outcome") == "unchanged_observed" && terminal.at("observation").at("plan_sha256") == record::sha(encode(*plan)) &&
               classify(*plan, read_observation(terminal.at("observation")), true) == Readback::no_effect;
    } catch (...) { return false; }
}

// Successful recovery pins the original boot, operation, planned NOR and
// health scope. It does not confirm health for the newly running boot.
inline std::optional<Resolution> resolve(const Plan& plan, good::Evidence evidence,
                                         const Observation& observed, bool child_quiesced) {
    if (!bound(plan, evidence)) { return {}; }
    const auto state = classify(plan, observed, child_quiesced);
    if (state != Readback::confirmed && state != Readback::historical_confirmed) { return {}; }
    try {
        const auto receipt = evidence.health_receipt.empty() ? expected_receipt(evidence.health_intent) : std::string(evidence.health_receipt);
        evidence.health_receipt = receipt;
        const auto recovered = good::make(evidence, plan.expected.running, plan.expected.nor,
                                         plan.expected.revision, plan.expected.previous_sha256);
        record::require(matches_completed(plan, recovered));
        return Resolution{receipt, recovered};
    } catch (...) { return {}; }
}
}  // namespace sbk::edge::rauc_health_plan_record
