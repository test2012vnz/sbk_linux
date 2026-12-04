#pragma once

#include "rauc_install_record.hpp"

#include <utility>

namespace sbk::edge::rauc_disarm_record {
namespace install = rauc_install_record;
namespace record = boot_effect_record;
using install::Json;
using install::NorStamp;
using install::Slot;

enum class DisarmReadback { unchanged, disabled, inconsistent };

inline constexpr std::string_view intent_format = "sbk.edge.qemu.disarm-intent";
inline constexpr std::string_view receipt_format = "sbk.edge.qemu.disarm-receipt";

struct Intent {
    std::uint32_t generation{};
    std::string boot, operation, install_intent_sha256, source_confirmation_sha256;
    Slot source{};
    NorStamp before, after;
    bool operator==(const Intent&) const = default;
};

struct Receipt {
    std::uint32_t generation{};
    std::string intent_sha256, boot;
    Slot source{};
    NorStamp observed;
    DisarmReadback outcome{};
    bool recovered{};
    bool operator==(const Receipt&) const = default;
};

inline bool valid_observation(const NorStamp& stamp) {
    return install::sha256(stamp.sector_sha256) && install::sha256(stamp.stable_sha256) &&
        stamp.source_attempts <= install::max_boot_attempts && stamp.target_attempts <= install::max_boot_attempts;
}

inline bool valid(const Intent& intent) {
    return intent.generation > 0 && record::uuid(intent.boot) && record::hex(intent.operation, 32) &&
        install::sha256(intent.install_intent_sha256) && install::sha256(intent.source_confirmation_sha256) &&
        install::valid_slot(intent.source) && valid_observation(intent.before) && install::valid(intent.after) &&
        intent.before.source_attempts > 0 && intent.before.source_attempts == intent.after.source_attempts &&
        (intent.before.target_attempts == 0 ? intent.before == intent.after :
            intent.before.sector_sha256 != intent.after.sector_sha256 && intent.before.stable_sha256 != intent.after.stable_sha256);
}

inline bool valid(const Receipt& receipt) {
    return receipt.generation > 0 && install::sha256(receipt.intent_sha256) && record::uuid(receipt.boot) &&
        install::valid_slot(receipt.source) && valid_observation(receipt.observed) &&
        ((receipt.outcome == DisarmReadback::disabled && receipt.observed.target_attempts == 0) ||
         (receipt.outcome == DisarmReadback::unchanged && receipt.observed.target_attempts > 0));
}

inline Intent bind(const install::Intent& install_intent, std::string operation,
                   std::string source_confirmation_sha256, const NorStamp& before) {
    Intent result{install_intent.generation, install_intent.boot, std::move(operation),
        record::sha(install::encode_intent(install_intent)), std::move(source_confirmation_sha256),
        install_intent.source, before, install_intent.nor_before};
    record::require(valid(result));
    return result;
}

inline std::string encode(const Intent& intent) {
    record::require(valid(intent));
    return Json{{"format", intent_format}, {"version", 1}, {"generation", intent.generation},
        {"boot", intent.boot}, {"operation", intent.operation}, {"source_slot", install::slot_name(intent.source)},
        {"install_intent_sha256", intent.install_intent_sha256}, {"source_confirmation_sha256", intent.source_confirmation_sha256},
        {"before", install::nor_json(intent.before)}, {"after", install::nor_json(intent.after)}}.dump() + '\n';
}

inline std::optional<Intent> decode_intent(std::string_view bytes) noexcept {
    try {
        const auto value = install::parse_json(bytes);
        record::exact(value, {"format", "version", "generation", "boot", "operation", "source_slot",
                             "install_intent_sha256", "source_confirmation_sha256", "before", "after"});
        record::require(value.at("format") == intent_format && record::integer(value.at("version"), 1) == 1);
        Intent intent{install::read_generation(value), value.at("boot").get<std::string>(), value.at("operation").get<std::string>(),
            value.at("install_intent_sha256").get<std::string>(), value.at("source_confirmation_sha256").get<std::string>(),
            install::read_slot(value.at("source_slot")), install::read_nor(value.at("before")), install::read_nor(value.at("after"))};
        if (valid(intent)) { return intent; }
    } catch (...) {}
    return {};
}

inline std::string encode(const Receipt& receipt) {
    record::require(valid(receipt));
    return Json{{"format", receipt_format}, {"version", 1}, {"generation", receipt.generation},
        {"intent_sha256", receipt.intent_sha256}, {"boot", receipt.boot}, {"source_slot", install::slot_name(receipt.source)},
        {"observed", install::nor_json(receipt.observed)},
        {"outcome", receipt.outcome == DisarmReadback::disabled ? "disabled" : "unchanged"},
        {"recovered", receipt.recovered}}.dump() + '\n';
}

inline std::optional<Receipt> decode_receipt(std::string_view bytes) noexcept {
    try {
        const auto value = install::parse_json(bytes);
        record::exact(value, {"format", "version", "generation", "intent_sha256", "boot", "source_slot", "observed", "outcome", "recovered"});
        record::require(value.at("format") == receipt_format && record::integer(value.at("version"), 1) == 1 &&
            (value.at("outcome") == "disabled" || value.at("outcome") == "unchanged") && value.at("recovered").is_boolean());
        Receipt receipt{install::read_generation(value), value.at("intent_sha256").get<std::string>(), value.at("boot").get<std::string>(),
            install::read_slot(value.at("source_slot")), install::read_nor(value.at("observed")),
            value.at("outcome") == "disabled" ? DisarmReadback::disabled : DisarmReadback::unchanged, value.at("recovered").get<bool>()};
        if (valid(receipt)) { return receipt; }
    } catch (...) {}
    return {};
}

inline DisarmReadback resolve(const Intent& intent, const NorStamp& observed, bool same_boot) {
    if (install::matches_nor(intent.after, observed, same_boot)) { return DisarmReadback::disabled; }
    if (install::matches_nor(intent.before, observed, same_boot)) { return DisarmReadback::unchanged; }
    return DisarmReadback::inconsistent;
}

inline std::optional<Receipt> observe(std::string_view intent_bytes, std::string_view boot, Slot running,
                                      const NorStamp& observed, bool quiesced, bool recovered) {
    const auto intent = decode_intent(intent_bytes);
    if (!quiesced || !intent || intent->source != running || (!recovered && intent->boot != boot)) { return {}; }
    Receipt receipt{intent->generation, record::sha(intent_bytes), std::string(boot), running, observed,
                    resolve(*intent, observed, intent->boot == boot), recovered};
    if (!valid(receipt)) { return {}; }
    return receipt;
}

inline bool matches(std::string_view intent_bytes, const Receipt& receipt) {
    const auto expected = observe(intent_bytes, receipt.boot, receipt.source, receipt.observed, true, receipt.recovered);
    return expected && *expected == receipt;
}

inline bool permits_install(std::string_view intent_bytes, const Receipt& receipt, const install::Intent& proposed,
                            std::string_view proposed_bytes) {
    const auto disarm = decode_intent(intent_bytes);
    return disarm && install::valid(proposed) && matches(intent_bytes, receipt) && !receipt.recovered &&
        receipt.outcome == DisarmReadback::disabled && receipt.generation == proposed.generation &&
        receipt.boot == proposed.boot && receipt.source == proposed.source && receipt.observed == proposed.nor_before &&
        disarm->install_intent_sha256 == record::sha(proposed_bytes);
}

}  // namespace sbk::edge::rauc_disarm_record
