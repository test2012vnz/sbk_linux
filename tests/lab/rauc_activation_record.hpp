#pragma once

#include "rauc_disarm_record.hpp"

namespace sbk::edge::rauc_activation_record {
namespace install = rauc_install_record;
namespace record = boot_effect_record;
using install::Json;
using install::NorStamp;
using install::Slot;

inline constexpr std::string_view intent_format = "sbk.edge.qemu.activation-intent";
inline constexpr std::string_view receipt_format = "sbk.edge.qemu.activation-receipt";
inline constexpr std::uint32_t trial_attempts = 1;
enum class Readback { activated, unchanged, inconsistent };

struct Intent {
    std::uint32_t generation{};
    std::string operation, boot, install_intent_sha256, install_receipt_sha256;
    Slot source{};
    NorStamp before, after;
    unsigned version{1};
    bool operator==(const Intent&) const = default;
};

struct Receipt {
    std::uint32_t generation{};
    std::string intent_sha256, boot;
    Slot running{};
    NorStamp observed;
    Readback outcome{};
    bool recovered{};
    bool operator==(const Receipt&) const = default;
};

inline bool valid(const Intent& value) {
    return (value.version==1||value.version==2)&&value.generation > 0 && record::hex(value.operation, 32) && record::uuid(value.boot) &&
        install::sha256(value.install_intent_sha256) && install::sha256(value.install_receipt_sha256) &&
        install::valid_slot(value.source) && install::valid(value.before) && value.before.source_attempts > 0 &&
        rauc_disarm_record::valid_observation(value.after) && value.after.source_attempts == value.before.source_attempts &&
        value.after.target_attempts == trial_attempts && value.before.sector_sha256 != value.after.sector_sha256;
}

inline Intent bind(std::string_view install_bytes, std::string_view receipt_bytes, std::string operation,
                   const NorStamp& after,unsigned version=1) {
    const auto installed = install::decode_intent(install_bytes);
    const auto receipt = install::decode_receipt(receipt_bytes);
    record::require(installed && receipt && install::matches(install_bytes, *receipt) && !receipt->recovered &&
                    receipt->outcome == install::Readback::installed && installed->boot == receipt->observed.boot);
    Intent result{installed->generation, std::move(operation), installed->boot, record::sha(install_bytes),
                  record::sha(receipt_bytes), installed->source, receipt->observed.nor, after};
    result.version=version;
    record::require(valid(result));
    return result;
}

inline std::string encode(const Intent& value) {
    record::require(valid(value));
    Json out{{"format", intent_format}, {"version", value.version}, {"generation", value.generation}, {"operation", value.operation},
        {"boot", value.boot}, {"source_slot", install::slot_name(value.source)}, {"install_intent_sha256", value.install_intent_sha256},
        {"install_receipt_sha256", value.install_receipt_sha256}, {"before", install::nor_json(value.before)},
        {"after", install::nor_json(value.after)}};
    if(value.version==2){out["dispatch_protocol"]="receipt-stage-v1";}return out.dump()+'\n';
}

inline std::optional<Intent> decode_intent(std::string_view bytes) noexcept {
    try {
        const auto value = install::parse_json(bytes);
        const auto version=record::integer(value.at("version"),2);record::require(version==1||version==2);
        if(version==1){record::exact(value, {"format", "version", "generation", "operation", "boot", "source_slot",
                             "install_intent_sha256", "install_receipt_sha256", "before", "after"});}
        else {record::exact(value, {"format", "version", "generation", "operation", "boot", "source_slot",
                             "install_intent_sha256", "install_receipt_sha256", "before", "after","dispatch_protocol"});
            record::require(value.at("dispatch_protocol")=="receipt-stage-v1");}
        record::require(value.at("format") == intent_format);
        Intent result{install::read_generation(value), value.at("operation").get<std::string>(), value.at("boot").get<std::string>(),
            value.at("install_intent_sha256").get<std::string>(), value.at("install_receipt_sha256").get<std::string>(),
            install::read_slot(value.at("source_slot")), install::read_nor(value.at("before")), install::read_nor(value.at("after"))};
        result.version=static_cast<unsigned>(version);
        if (valid(result)) { return result; }
    } catch (...) {}
    return {};
}

inline bool bound(const Intent& activation, std::string_view install_bytes, std::string_view receipt_bytes) {
    try { return bind(install_bytes, receipt_bytes, activation.operation, activation.after,activation.version) == activation; }
    catch (...) { return false; }
}

inline bool valid(const Receipt& receipt) {
    return receipt.generation > 0 && install::sha256(receipt.intent_sha256) && record::uuid(receipt.boot) &&
        install::valid_slot(receipt.running) && rauc_disarm_record::valid_observation(receipt.observed) &&
        (receipt.outcome == Readback::activated || (receipt.outcome == Readback::unchanged && receipt.recovered));
}

inline Readback classify(const Intent& intent, std::string_view boot, Slot running, const NorStamp& observed) {
    if (intent.boot == boot) {
        if (running != intent.source) { return Readback::inconsistent; }
        if (observed == intent.after) { return Readback::activated; }
        if (observed == intent.before) { return Readback::unchanged; }
    } else {
        if (running == intent.source && install::matches_nor(intent.before, observed, false)) { return Readback::unchanged; }
        if (observed.stable_sha256 != intent.after.stable_sha256 || observed.sector_sha256 == intent.after.sector_sha256 ||
            observed.target_attempts != 0) { return Readback::inconsistent; }
        if (running != intent.source && observed.source_attempts == intent.after.source_attempts) { return Readback::activated; }
        if (running == intent.source && observed.source_attempts < intent.after.source_attempts) { return Readback::activated; }
    }
    return Readback::inconsistent;
}

inline std::optional<Receipt> observe(std::string_view bytes, std::string_view boot, Slot running,
                                      const NorStamp& observed, bool quiesced, bool recovered) {
    const auto intent = decode_intent(bytes);
    if (!intent || !quiesced || (!recovered && intent->boot != boot)) { return {}; }
    Receipt result{intent->generation, record::sha(bytes), std::string(boot), running, observed,
                   classify(*intent, boot, running, observed), recovered};
    if (valid(result)) { return result; }
    return {};
}

inline std::string encode(const Receipt& value) {
    record::require(valid(value));
    return Json{{"format", receipt_format}, {"version", 1}, {"generation", value.generation},
        {"intent_sha256", value.intent_sha256}, {"boot", value.boot}, {"running_slot", install::slot_name(value.running)},
        {"observed", install::nor_json(value.observed)}, {"outcome", value.outcome == Readback::activated ? "activated" : "unchanged"},
        {"recovered", value.recovered}}.dump() + '\n';
}

inline std::optional<Receipt> decode_receipt(std::string_view bytes) noexcept {
    try {
        const auto value = install::parse_json(bytes);
        record::exact(value, {"format", "version", "generation", "intent_sha256", "boot", "running_slot", "observed", "outcome", "recovered"});
        record::require(value.at("format") == receipt_format && record::integer(value.at("version"), 1) == 1 &&
            value.at("recovered").is_boolean() && (value.at("outcome") == "activated" || value.at("outcome") == "unchanged"));
        Receipt result{install::read_generation(value), value.at("intent_sha256").get<std::string>(), value.at("boot").get<std::string>(),
            install::read_slot(value.at("running_slot")), install::read_nor(value.at("observed")),
            value.at("outcome") == "activated" ? Readback::activated : Readback::unchanged, value.at("recovered").get<bool>()};
        if (valid(result)) { return result; }
    } catch (...) {}
    return {};
}

inline bool matches(std::string_view intent_bytes, const Receipt& receipt) {
    const auto expected = observe(intent_bytes, receipt.boot, receipt.running, receipt.observed, true, receipt.recovered);
    return expected && *expected == receipt;
}
// Only receipt.next may contain this pending witness; never a terminal receipt.
inline std::string dispatch_pending(std::string_view intent_bytes) {
    const auto intent=decode_intent(intent_bytes);record::require(intent&&intent->version==2);
    return Json{{"format","sbk.edge.qemu.activation-dispatch-pending"},{"version",1},
        {"intent_sha256",record::sha(intent_bytes)}}.dump()+'\n';
}
inline bool matches_dispatch(std::string_view intent_bytes,std::string_view bytes) noexcept {
    try{return dispatch_pending(intent_bytes)==bytes;}catch(...){return false;}
}
}  // namespace sbk::edge::rauc_activation_record
