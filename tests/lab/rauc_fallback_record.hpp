#pragma once

#include "rauc_last_good_record.hpp"

#include <cstdint>
#include <charconv>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace sbk::edge::rauc_fallback_record {
namespace good = rauc_last_good_record;
namespace install = rauc_install_record;
namespace record = boot_effect_record;
using install::Json;
using install::NorStamp;
using install::Slot;
inline constexpr std::string_view format = "sbk.edge.qemu.fallback-observation";

// A codec-level observation, not a health receipt or install permission.
// The native assembler must measure the preimage and the image/boot context.
struct Record {
    std::uint32_t generation{}, previous_revision{};
    std::string previous_sha256, install_sha256, activation_sha256, boot;
    Slot from{}, running{};
    std::string source_sha256, other_sha256;
    NorStamp before;
    std::string restored_stable_sha256;
    bool operator==(const Record&) const = default;
};

struct Evidence {
    std::string_view previous_good;
    good::Evidence previous_health;
};

struct Leaf { std::uint32_t generation{}; std::string boot; };

inline std::string name(std::uint32_t generation, std::string_view boot) {
    record::require(generation > 0 && record::uuid(boot));
    std::string compact(boot); std::erase(compact, '-');
    return "fallback-" + std::to_string(generation) + '-' + compact + ".json";
}

inline std::optional<Leaf> leaf(std::string_view path) noexcept {
    try {
        if (!path.starts_with("fallback-") || !path.ends_with(".json")) { return {}; }
        const auto middle = path.find('-', 9);
        if (middle == path.npos) { return {}; }
        const auto number = path.substr(9, middle - 9), compact = path.substr(middle + 1, path.size() - middle - 6);
        std::uint32_t generation{};
        const auto parsed = std::from_chars(number.data(), number.data() + number.size(), generation);
        if (number.empty() || number.starts_with('0') || generation == 0 || parsed.ec != std::errc{} ||
            parsed.ptr != number.data() + number.size() || !record::hex(compact, 32)) { return {}; }
        std::string boot(compact);
        boot.insert(20, "-"); boot.insert(16, "-"); boot.insert(12, "-"); boot.insert(8, "-");
        if (name(generation, boot) != path) { return {}; }
        return Leaf{generation, std::move(boot)};
    } catch (...) { return {}; }
}

inline bool valid(const Record& value) {
    return value.generation > 0 && value.previous_revision > 0 &&
        value.previous_revision < std::numeric_limits<std::uint32_t>::max() &&
        install::sha256(value.previous_sha256) && install::sha256(value.install_sha256) &&
        install::sha256(value.activation_sha256) && record::uuid(value.boot) &&
        install::valid_slot(value.from) && install::valid_slot(value.running) && value.from != value.running &&
        install::sha256(value.source_sha256) && install::sha256(value.other_sha256) &&
        rauc_disarm_record::valid_observation(value.before) && value.before.target_attempts == 0 &&
        value.before.source_attempts < install::max_boot_attempts && install::sha256(value.restored_stable_sha256);
}

inline std::string encode(const Record& value) {
    record::require(valid(value));
    return Json{{"format", format}, {"version", 1}, {"generation", value.generation},
        {"previous_revision", value.previous_revision}, {"previous_sha256", value.previous_sha256},
        {"install_sha256", value.install_sha256}, {"activation_sha256", value.activation_sha256},
        {"boot", value.boot}, {"from_slot", install::slot_name(value.from)},
        {"running_slot", install::slot_name(value.running)}, {"source_sha256", value.source_sha256},
        {"other_sha256", value.other_sha256}, {"before", install::nor_json(value.before)},
        {"restored_stable_sha256", value.restored_stable_sha256}}.dump() + '\n';
}

inline std::optional<Record> decode(std::string_view bytes) noexcept {
    try {
        const auto value = install::parse_json(bytes);
        record::exact(value, {"format", "version", "generation", "previous_revision", "previous_sha256",
            "install_sha256", "activation_sha256", "boot", "from_slot", "running_slot", "source_sha256",
            "other_sha256", "before", "restored_stable_sha256"});
        record::require(value.at("format") == format && record::integer(value.at("version"), 1) == 1);
        Record out{install::read_generation(value),
            static_cast<std::uint32_t>(record::integer(value.at("previous_revision"), UINT32_MAX)),
            value.at("previous_sha256").get<std::string>(), value.at("install_sha256").get<std::string>(),
            value.at("activation_sha256").get<std::string>(), value.at("boot").get<std::string>(),
            install::read_slot(value.at("from_slot")), install::read_slot(value.at("running_slot")),
            value.at("source_sha256").get<std::string>(), value.at("other_sha256").get<std::string>(),
            install::read_nor(value.at("before")), value.at("restored_stable_sha256").get<std::string>()};
        if (valid(out)) { return out; }
    } catch (...) {}
    return {};
}

// The history owner additionally checks sequence, protected files and reader
// floors. Pure metadata equality here never authenticates a native boot.
inline bool bound(const Record& value, const Evidence& evidence) noexcept {
    try {
        const auto previous = good::decode(evidence.previous_good);
        const auto installed = install::decode_intent(evidence.previous_health.install_intent);
        if (!valid(value) || !previous || !installed || !good::bound(*previous, evidence.previous_health)) { return false; }
        return value.generation == installed->generation && value.generation == previous->generation &&
            value.previous_revision == previous->revision && value.previous_sha256 == record::sha(evidence.previous_good) &&
            value.install_sha256 == previous->install_sha256 && value.activation_sha256 == previous->activation_sha256 &&
            value.boot != previous->boot && value.boot != installed->boot && value.from == installed->target &&
            value.from == previous->running && value.running == installed->source &&
            value.source_sha256 == previous->other_sha256 && value.other_sha256 == previous->source_sha256 &&
            previous->nor.target_attempts > 0 && value.before.source_attempts < previous->nor.target_attempts &&
            value.before.sector_sha256 != previous->nor.sector_sha256 && value.restored_stable_sha256 == previous->nor.stable_sha256;
    } catch (...) { return false; }
}

inline Record describe(const Evidence& evidence, std::string boot, Slot running,
                       NorStamp before, std::string restored_stable_sha256) {
    const auto previous = good::decode(evidence.previous_good);
    record::require(previous.has_value());
    Record out{previous->generation, previous->revision, record::sha(evidence.previous_good),
        previous->install_sha256, previous->activation_sha256, std::move(boot), previous->running, running,
        previous->other_sha256, previous->source_sha256, std::move(before), std::move(restored_stable_sha256)};
    record::require(bound(out, evidence));
    return out;
}

inline bool permits_health_intent(const Record& value, const Evidence& evidence, std::string_view bytes) noexcept {
    try {
        if (!bound(value, evidence)) { return false; }
        const auto health = record::parse(bytes, record::Kind::intent);
        const auto installed = install::decode_intent(evidence.previous_health.install_intent);
        const auto previous = good::decode(evidence.previous_good);
        if (!health || health->at("version") != 5 || !installed || !previous) { return false; }
        const auto request = update::development::decode_confirmation_request(health->at("context").at("request").get<std::string>());
        const auto hex = [](const auto& identity_bytes) {
            constexpr char digits[] = "0123456789abcdef"; std::string out;
            for (const auto byte : identity_bytes) { out += digits[byte >> 4U]; out += digits[byte & 15U]; }
            return out;
        };
        return request && request->binding && health->at("boot") == value.boot && health->at("operation") != previous->operation &&
            health->at("before") == value.before.sector_sha256 && request->binding->slot == install::slot_name(value.running) &&
            hex(request->binding->job) == installed->job && hex(request->binding->release) == value.source_sha256;
    } catch (...) { return false; }
}

inline bool permits_last_good(const Record& value, const Evidence& evidence,
                              const good::Record& completed, const good::Evidence& health) noexcept {
    try {
        return permits_health_intent(value, evidence, health.health_intent) && good::bound(completed, health) &&
            health.install_intent == evidence.previous_health.install_intent &&
            health.install_receipt == evidence.previous_health.install_receipt &&
            health.activation_intent == evidence.previous_health.activation_intent &&
            completed.generation == value.generation && completed.revision == value.previous_revision + 1U &&
            completed.previous_sha256 == value.previous_sha256 && completed.boot == value.boot && completed.running == value.running &&
            completed.source_sha256 == value.source_sha256 && completed.other_sha256 == value.other_sha256 &&
            completed.nor.target_attempts == value.before.target_attempts;
    } catch (...) { return false; }
}
} // namespace sbk::edge::rauc_fallback_record
