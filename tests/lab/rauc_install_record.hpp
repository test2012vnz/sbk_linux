#pragma once

#include "boot_effect_record.hpp"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace sbk::edge::rauc_install_record {
namespace record = boot_effect_record;
using record::Json;

inline constexpr std::size_t max_record_bytes = 4096;
inline constexpr std::uint32_t max_boot_attempts = 3;
inline constexpr std::uint64_t small_slot_bytes = 64U * 1024 * 1024;
inline constexpr std::uint64_t large_slot_bytes = 256U * 1024 * 1024;
inline constexpr std::string_view intent_format = "sbk.edge.qemu.install-intent";
inline constexpr std::string_view receipt_format = "sbk.edge.qemu.install-receipt";

enum class Slot { a, b };
enum class Readback { unverified, installed, unchanged, partial, inconsistent };

struct NorStamp {
    std::string sector_sha256, stable_sha256;
    std::uint32_t source_attempts{}, target_attempts{};
    bool operator==(const NorStamp&) const = default;
};

struct Intent {
    std::uint32_t generation{};
    std::string job, release_sha256, boot;
    Slot source{}, target{};
    std::uint64_t image_bytes{};
    std::string bundle_sha256, policy_sha256, inventory_sha256;
    std::string source_sha256, target_before_sha256, candidate_sha256;
    NorStamp nor_before;
    bool operator==(const Intent&) const = default;
};

struct Observation {
    std::string boot;
    Slot running{};
    std::uint64_t image_bytes{};
    std::string source_sha256, target_sha256;
    NorStamp nor;
    bool operator==(const Observation&) const = default;
};

struct Receipt {
    std::uint32_t generation{};
    std::string intent_sha256;
    Observation observed;
    Readback outcome{};
    bool recovered{};
    bool operator==(const Receipt&) const = default;
};

inline bool valid_slot(Slot slot) { return slot == Slot::a || slot == Slot::b; }
inline std::string_view slot_name(Slot slot) {
    record::require(valid_slot(slot));
    return slot == Slot::a ? "A" : "B";
}
inline Slot read_slot(const Json& value) {
    record::require(value == "A" || value == "B");
    return value == "A" ? Slot::a : Slot::b;
}
inline bool valid_image_size(std::uint64_t value) {
    return value == small_slot_bytes || value == large_slot_bytes;
}
inline bool sha256(std::string_view value) { return record::hex(value, 64); }
inline bool valid(const NorStamp& stamp) {
    return sha256(stamp.sector_sha256) && sha256(stamp.stable_sha256) &&
        stamp.source_attempts <= max_boot_attempts && stamp.target_attempts == 0;
}
inline bool valid(const Intent& intent) {
    return intent.generation > 0 && record::hex(intent.job, 32) && sha256(intent.release_sha256) &&
        record::uuid(intent.boot) && valid_slot(intent.source) && valid_slot(intent.target) &&
        intent.source != intent.target && valid_image_size(intent.image_bytes) &&
        sha256(intent.bundle_sha256) && sha256(intent.policy_sha256) && sha256(intent.inventory_sha256) &&
        sha256(intent.source_sha256) && sha256(intent.target_before_sha256) && sha256(intent.candidate_sha256) &&
        intent.target_before_sha256 != intent.candidate_sha256 && valid(intent.nor_before) &&
        intent.nor_before.source_attempts > 0;
}
inline bool valid(const Observation& observed) {
    return record::uuid(observed.boot) && valid_slot(observed.running) && valid_image_size(observed.image_bytes) &&
        sha256(observed.source_sha256) && sha256(observed.target_sha256) && valid(observed.nor);
}

inline bool matches_nor(const NorStamp& expected, const NorStamp& actual, bool same_boot) {
    if (same_boot) { return expected == actual; }
    return expected.stable_sha256 == actual.stable_sha256 && expected.sector_sha256 != actual.sector_sha256 &&
        actual.source_attempts < expected.source_attempts && expected.target_attempts == actual.target_attempts;
}

// The Root assembler derives stable_sha256 from the validated layout and all
// protected NOR bytes except the known source counter and its CRC. It supplies
// actual slot measurements after installer quiescence under the same lease.
inline Readback classify(const Intent& intent, const Observation& observed, bool child_quiesced) {
    if (!child_quiesced) { return Readback::unverified; }
    if (!valid(intent) || !valid(observed) || intent.source != observed.running ||
        intent.image_bytes != observed.image_bytes || intent.source_sha256 != observed.source_sha256) {
        return Readback::inconsistent;
    }
    if (!matches_nor(intent.nor_before, observed.nor, intent.boot == observed.boot)) { return Readback::inconsistent; }
    if (observed.target_sha256 == intent.candidate_sha256) { return Readback::installed; }
    if (observed.target_sha256 == intent.target_before_sha256) { return Readback::unchanged; }
    return Readback::partial;
}

inline Json nor_json(const NorStamp& stamp) {
    return {{"sector_sha256", stamp.sector_sha256}, {"stable_sha256", stamp.stable_sha256},
            {"source_attempts", stamp.source_attempts}, {"target_attempts", stamp.target_attempts}};
}
inline NorStamp read_nor(const Json& value) {
    record::exact(value, {"sector_sha256", "stable_sha256", "source_attempts", "target_attempts"});
    return {value.at("sector_sha256").get<std::string>(), value.at("stable_sha256").get<std::string>(),
            static_cast<std::uint32_t>(record::integer(value.at("source_attempts"), max_boot_attempts)),
            static_cast<std::uint32_t>(record::integer(value.at("target_attempts"), max_boot_attempts))};
}
inline Json observation_json(const Observation& observed) {
    return {{"boot", observed.boot}, {"running_slot", slot_name(observed.running)}, {"image_bytes", observed.image_bytes},
            {"source_sha256", observed.source_sha256}, {"target_sha256", observed.target_sha256}, {"nor", nor_json(observed.nor)}};
}
inline Observation read_observation(const Json& value) {
    record::exact(value, {"boot", "running_slot", "image_bytes", "source_sha256", "target_sha256", "nor"});
    return {value.at("boot").get<std::string>(), read_slot(value.at("running_slot")),
            static_cast<std::uint64_t>(record::integer(value.at("image_bytes"), large_slot_bytes)),
            value.at("source_sha256").get<std::string>(), value.at("target_sha256").get<std::string>(), read_nor(value.at("nor"))};
}
inline Json parse_json(std::string_view bytes) {
    record::require(!bytes.empty() && bytes.size() <= max_record_bytes && bytes.find('\0') == bytes.npos &&
                    !bytes.starts_with("\xef\xbb\xbf"));
    std::vector<std::set<std::string>> keys;
    unsigned events{};
    return Json::parse(bytes, [&](int depth, Json::parse_event_t event, Json& item) {
        record::require(depth <= 4 && ++events <= 128);
        if (event == Json::parse_event_t::object_start) { keys.emplace_back(); }
        else if (event == Json::parse_event_t::key) { record::require(!keys.empty() && keys.back().insert(item.get<std::string>()).second); }
        else if (event == Json::parse_event_t::object_end) { keys.pop_back(); }
        return true;
    });
}
inline std::uint32_t read_generation(const Json& value) {
    const auto generation = record::integer(value.at("generation"), std::numeric_limits<std::uint32_t>::max());
    record::require(generation > 0);
    return static_cast<std::uint32_t>(generation);
}

inline std::string encode_intent(const Intent& intent) {
    record::require(valid(intent));
    return Json{{"format", intent_format}, {"version", 1}, {"generation", intent.generation},
                {"job", intent.job}, {"release_sha256", intent.release_sha256}, {"install_boot", intent.boot},
                {"source_slot", slot_name(intent.source)}, {"target_slot", slot_name(intent.target)}, {"image_bytes", intent.image_bytes},
                {"bundle_sha256", intent.bundle_sha256}, {"policy_sha256", intent.policy_sha256}, {"inventory_sha256", intent.inventory_sha256},
                {"source_sha256", intent.source_sha256}, {"target_before_sha256", intent.target_before_sha256},
                {"candidate_sha256", intent.candidate_sha256}, {"nor_before", nor_json(intent.nor_before)}}.dump() + '\n';
}
inline std::optional<Intent> decode_intent(std::string_view bytes) noexcept {
    try {
        const auto value = parse_json(bytes);
        record::exact(value, {"format", "version", "generation", "job", "release_sha256", "install_boot", "source_slot", "target_slot",
                              "image_bytes", "bundle_sha256", "policy_sha256", "inventory_sha256", "source_sha256", "target_before_sha256",
                              "candidate_sha256", "nor_before"});
        record::require(value.at("format") == intent_format && record::integer(value.at("version"), 1) == 1);
        Intent intent{read_generation(value), value.at("job").get<std::string>(), value.at("release_sha256").get<std::string>(),
                      value.at("install_boot").get<std::string>(), read_slot(value.at("source_slot")), read_slot(value.at("target_slot")),
                      static_cast<std::uint64_t>(record::integer(value.at("image_bytes"), large_slot_bytes)),
                      value.at("bundle_sha256").get<std::string>(), value.at("policy_sha256").get<std::string>(), value.at("inventory_sha256").get<std::string>(),
                      value.at("source_sha256").get<std::string>(), value.at("target_before_sha256").get<std::string>(),
                      value.at("candidate_sha256").get<std::string>(), read_nor(value.at("nor_before"))};
        record::require(valid(intent));
        return intent;
    } catch (...) { return {}; }
}
inline bool valid(const Receipt& receipt) {
    return receipt.generation > 0 && sha256(receipt.intent_sha256) && valid(receipt.observed) &&
        (receipt.outcome == Readback::installed || (receipt.recovered && receipt.outcome == Readback::unchanged));
}
inline std::string encode_receipt(const Receipt& receipt) {
    record::require(valid(receipt));
    return Json{{"format", receipt_format}, {"version", 1}, {"generation", receipt.generation},
                {"intent_sha256", receipt.intent_sha256}, {"observed", observation_json(receipt.observed)},
                {"outcome", receipt.outcome == Readback::installed ? "installed" : "unchanged"}, {"recovered", receipt.recovered}}.dump() + '\n';
}
inline std::optional<Receipt> decode_receipt(std::string_view bytes) noexcept {
    try {
        const auto value = parse_json(bytes);
        record::exact(value, {"format", "version", "generation", "intent_sha256", "observed", "outcome", "recovered"});
        record::require(value.at("format") == receipt_format && record::integer(value.at("version"), 1) == 1 &&
                        value.at("recovered").is_boolean() && (value.at("outcome") == "installed" || value.at("outcome") == "unchanged"));
        Receipt receipt{read_generation(value), value.at("intent_sha256").get<std::string>(), read_observation(value.at("observed")),
                        value.at("outcome") == "installed" ? Readback::installed : Readback::unchanged, value.at("recovered").get<bool>()};
        record::require(valid(receipt));
        return receipt;
    } catch (...) { return {}; }
}

// These records bind evidence; only the native installer owner can authorize
// the effect. A recovered receipt never grants another dispatch.
inline std::optional<Receipt> make_receipt(std::string_view intent_bytes, const Observation& observed,
                                           bool child_quiesced, bool recovered) {
    const auto intent = decode_intent(intent_bytes);
    if (!intent || (!recovered && intent->boot != observed.boot)) { return {}; }
    const auto outcome = classify(*intent, observed, child_quiesced);
    if (outcome != Readback::installed && !(recovered && outcome == Readback::unchanged)) { return {}; }
    return Receipt{intent->generation, record::sha(intent_bytes), observed, outcome, recovered};
}
inline bool matches(std::string_view intent_bytes, const Receipt& receipt) {
    const auto expected = make_receipt(intent_bytes, receipt.observed, true, receipt.recovered);
    return expected && *expected == receipt;
}

}  // namespace sbk::edge::rauc_install_record
