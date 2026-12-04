#pragma once

#include "rauc_activation_record.hpp"

namespace sbk::edge::rauc_last_good_record {
namespace install = rauc_install_record;
namespace activation = rauc_activation_record;
namespace record = boot_effect_record;
using install::Json;
using install::Slot;
using install::NorStamp;
inline constexpr std::string_view format = "sbk.edge.qemu.last-good";

struct Evidence {
    std::string_view install_intent, install_receipt, activation_intent, health_intent, health_receipt;
};

struct Record {
    std::uint32_t generation{}, revision{};
    std::string previous_sha256, install_sha256, activation_sha256, health_intent_sha256, health_receipt_sha256;
    std::string operation, boot, source_sha256, other_sha256;
    Slot running{};
    NorStamp nor;
    bool operator==(const Record&) const = default;
};

inline bool valid(const Record& value) {
    return value.generation > 0 && value.revision > 0 &&
        (value.revision == 1 ? value.previous_sha256.empty() : install::sha256(value.previous_sha256)) &&
        install::sha256(value.install_sha256) && install::sha256(value.activation_sha256) &&
        install::sha256(value.health_intent_sha256) && install::sha256(value.health_receipt_sha256) &&
        record::hex(value.operation, 32) && record::uuid(value.boot) && install::valid_slot(value.running) &&
        install::sha256(value.source_sha256) && install::sha256(value.other_sha256) &&
        rauc_disarm_record::valid_observation(value.nor) && value.nor.source_attempts == install::max_boot_attempts;
}

inline std::string encode(const Record& value) {
    record::require(valid(value));
    return Json{{"format", format}, {"version", 1}, {"generation", value.generation}, {"revision", value.revision},
        {"previous_sha256", value.previous_sha256}, {"install_sha256", value.install_sha256}, {"activation_sha256", value.activation_sha256},
        {"health_intent_sha256", value.health_intent_sha256}, {"health_receipt_sha256", value.health_receipt_sha256},
        {"operation", value.operation}, {"boot", value.boot}, {"source_sha256", value.source_sha256}, {"other_sha256", value.other_sha256},
        {"running_slot", install::slot_name(value.running)}, {"nor", install::nor_json(value.nor)}}.dump() + '\n';
}

inline std::optional<Record> decode(std::string_view bytes) noexcept {
    try {
        const auto value = install::parse_json(bytes);
        record::exact(value, {"format", "version", "generation", "revision", "previous_sha256", "install_sha256", "activation_sha256",
            "health_intent_sha256", "health_receipt_sha256", "operation", "boot", "source_sha256", "other_sha256", "running_slot", "nor"});
        record::require(value.at("format") == format && record::integer(value.at("version"), 1) == 1);
        Record out{install::read_generation(value), static_cast<std::uint32_t>(record::integer(value.at("revision"), UINT32_MAX)),
            value.at("previous_sha256").get<std::string>(), value.at("install_sha256").get<std::string>(),
            value.at("activation_sha256").get<std::string>(), value.at("health_intent_sha256").get<std::string>(),
            value.at("health_receipt_sha256").get<std::string>(), value.at("operation").get<std::string>(), value.at("boot").get<std::string>(),
            value.at("source_sha256").get<std::string>(), value.at("other_sha256").get<std::string>(),
            install::read_slot(value.at("running_slot")), install::read_nor(value.at("nor"))};
        if (valid(out)) { return out; }
    } catch (...) {}
    return {};
}

inline Record make(const Evidence& evidence, Slot running, const NorStamp& nor, std::uint32_t revision, std::string previous_sha256) {
    const auto installed = install::decode_intent(evidence.install_intent);
    const auto active = activation::decode_intent(evidence.activation_intent);
    const auto intent = record::parse(evidence.health_intent, record::Kind::intent);
    const auto receipt = record::parse(evidence.health_receipt, record::Kind::receipt);
    record::require(installed && active && activation::bound(*active, evidence.install_intent, evidence.install_receipt) &&
        intent && receipt && intent->at("version") >= 4 && record::same_operation(*intent, *receipt) &&
        (receipt->at("reconciled") == true || receipt->at("observed_exit") == 0) &&
        receipt->at("action") == (running == Slot::a ? "rauc-healthy-A" : "rauc-healthy-B") &&
        receipt->at("after") == nor.sector_sha256);
    record::require(receipt->at("boot") != installed->boot);
    const auto admitted = update::development::decode_confirmation_response(receipt->at("context").at("admission").get<std::string>());
    record::require(admitted && admitted->observation);
    const auto& binding = admitted->observation->binding;
    const auto hex = [](const auto& bytes) {
        constexpr char digits[] = "0123456789abcdef";
        std::string out;
        for (const auto byte : bytes) { out += digits[byte >> 4U]; out += digits[byte & 15U]; }
        return out;
    };
    auto compact = receipt->at("boot").get<std::string>();
    std::erase(compact, '-');
    const bool candidate = running == installed->target;
    const auto& image = candidate ? installed->candidate_sha256 : installed->source_sha256;
    const auto& other = candidate ? installed->source_sha256 : installed->candidate_sha256;
    record::require(hex(binding.job) == installed->job && hex(binding.boot) == compact &&
                    binding.slot == install::slot_name(running) && hex(binding.release) == image);
    Record out{installed->generation, revision, std::move(previous_sha256), record::sha(evidence.install_intent),
        record::sha(evidence.activation_intent), record::sha(evidence.health_intent), record::sha(evidence.health_receipt),
        receipt->at("operation").get<std::string>(), receipt->at("boot").get<std::string>(), image, other, running, nor};
    record::require(valid(out));
    return out;
}

inline bool bound(const Record& value, const Evidence& evidence) {
    try { return make(evidence, value.running, value.nor, value.revision, value.previous_sha256) == value; }
    catch (...) { return false; }
}

inline bool matches_boot(const Record& good, std::string_view boot, Slot running, const NorStamp& observed) {
    return valid(good) && record::uuid(boot) && good.running == running &&
           rauc_disarm_record::valid_observation(observed) &&
           install::matches_nor(good.nor, observed, good.boot == boot);
}
}  // namespace sbk::edge::rauc_last_good_record
