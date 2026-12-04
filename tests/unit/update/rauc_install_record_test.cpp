#include "rauc_install_record.hpp"
#include "rauc_install_journal.hpp"
#include "rauc_install_nor.hpp"
#include "rauc_install_guard.hpp"
#include "rauc_activation_guard.hpp"
#include "rauc_generation_source.hpp"
#include "rauc_health_plan_journal.hpp"
#include "rauc_health_capacity.hpp"
#include "rauc_atomic_file.hpp"
#include "rauc_fallback_journal.hpp"
#include "rauc_install_support.hpp"
#include "rauc_reader_inventory.hpp"
#include "rauc_confirmation_scope.hpp"
#include "rauc_journal_slot_adapter.hpp"
#include "support/durable_test_support.hpp"

#include <gtest/gtest.h>
#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <string_view>
#include <stop_token>
#include <utility>
#include <vector>
#include <sys/wait.h>
#include <linux/falloc.h>

namespace {
namespace install = sbk::edge::rauc_install_record;
namespace journal = sbk::edge::rauc_install_journal;
namespace readers = sbk::edge::root_journal_readers;
namespace inventory = sbk::edge::root_reader_inventory;
namespace slots = sbk::edge::rauc_install_support;
namespace nor = sbk::edge::rauc_install_nor;
namespace disarm = sbk::edge::rauc_disarm_record;
namespace guard = sbk::edge::rauc_install_guard;
namespace activation = sbk::edge::rauc_activation_record;
namespace activation_guard = sbk::edge::rauc_activation_guard;
namespace generation_source = sbk::edge::rauc_generation_source;
namespace good = sbk::edge::rauc_last_good_record;
namespace health_plan = sbk::edge::rauc_health_plan_record;
namespace plan_store = sbk::edge::rauc_health_plan_journal;
namespace atomic_file = sbk::edge::rauc_atomic_file;
namespace fallback = sbk::edge::rauc_fallback_record;
namespace fallback_store = sbk::edge::rauc_fallback_journal;
using install::Readback;
using install::Slot;

std::string digest(char value) { return std::string(64, value); }

install::Intent intent_for(Slot source = Slot::a) {
    return {1, std::string(32, '1'), digest('2'), "12000000-0000-0000-0000-000000000000",
            source, source == Slot::a ? Slot::b : Slot::a, 64U * 1024 * 1024,
            digest('3'), digest('4'), digest('5'), digest('6'), digest('7'), digest('8'),
            {digest('9'), digest('a'), 2, 0}};
}

install::Observation observe(const install::Intent& intent, std::string target_sha256) {
    return {intent.boot, intent.source, intent.image_bytes, intent.source_sha256, std::move(target_sha256), intent.nor_before};
}

template<class Entries>
std::string seal_entries(const Entries& entries) {
    std::string bytes(4, '\0');
    for (const auto& entry : entries) {
        bytes += entry;
        bytes.push_back('\0');
    }
    bytes.resize(SBK_LAB_ENV_BYTES, '\0');
    std::uint32_t crc = 0xffffffffU;
    for (std::size_t i = 4; i < bytes.size(); ++i) {
        crc ^= static_cast<unsigned char>(bytes[i]);
        for (unsigned bit = 0; bit < 8; ++bit) { crc = crc & 1U ? (crc >> 1U) ^ 0xedb88320U : crc >> 1U; }
    }
    crc ^= 0xffffffffU;
    for (unsigned i = 0; i < 4; ++i) { bytes[i] = static_cast<char>((crc >> (i * 8U)) & 0xffU); }
    bytes.resize(SBK_LAB_ERASE_BYTES, '\xff');
    return bytes;
}

std::string seal_state(const slots::Map& state) {
    std::vector<std::string> entries;
    for (const auto& [key, value] : state) { entries.push_back(key + '=' + value); }
    return seal_entries(entries);
}

std::string sector_for(const slots::SlotRoles& slots, char source, char target, std::string_view unrelated = "retained",
                       bool move_target = false) {
    std::array entries{std::string("BOOT_ORDER=") + slots.source().name + ' ' + slots.target().name,
                       std::string(slots.source().counter) + '=' + source,
                       std::string(slots.target().counter) + '=' + target,
                       "UNRELATED=" + std::string(unrelated)};
    if (move_target) { std::swap(entries[2], entries[3]); }
    return seal_entries(entries);
}

TEST(RaucInstallNor, FallbackHealthProposalMustAgreeWithTheStrictAfterStamp) {
    namespace scope = sbk::edge::rauc_confirmation_lab;
    for (const auto running : {Slot::a, Slot::b}) {
        const slots::SlotRoles roles{running};
        slots::Map before{{"BOOT_ORDER", std::string(roles.target().name) + ' ' + roles.source().name},
            {roles.source().counter, "2"}, {roles.target().counter, "0"}, {"UNRELATED", "same"}};
        const auto sector = seal_state(before);
        // R4/R5 reached the native hook with this legacy proposal. A journal-
        // only probe with an invented primary order would miss the rejection.
        const auto legacy = scope::healthy_boot_state(before, roles.source().name);
        EXPECT_THROW(nor::stamp(seal_state(legacy), roles), std::runtime_error);
        const auto corrected = scope::healthy_boot_state(before, roles.source().name, scope::HealthBootOrder::promote_exhausted_fallback);
        const auto after = seal_state(corrected);
        const auto stamp = nor::stamp(after, roles);
        EXPECT_EQ(stamp.source_attempts, 3U); EXPECT_EQ(stamp.target_attempts, 0U);
        EXPECT_EQ(std::string_view(sector).substr(SBK_LAB_ENV_BYTES), std::string_view(after).substr(SBK_LAB_ENV_BYTES));
        EXPECT_EQ(corrected.at("UNRELATED"), before.at("UNRELATED"));
        EXPECT_EQ(nor::health_preimage_stamp(sector, roles).source_attempts, 2U);
    }
}
TEST(RaucInstallNor, HashesOnlyKnownSourceCounterDifferentlyAcrossBoots) {
    for (const auto source : {Slot::a, Slot::b}) {
        const slots::SlotRoles roles{source};
        const auto initial = sector_for(roles, '2', '0', "BOOT_A_LEFT=3", true);
        const auto stamp = nor::stamp(initial, roles);
        auto rebooted = sector_for(roles, '1', '0', "BOOT_A_LEFT=3");
        const auto after = nor::stamp(rebooted, roles);
        EXPECT_NE(stamp.sector_sha256, after.sector_sha256);
        EXPECT_EQ(stamp.stable_sha256, after.stable_sha256);
        EXPECT_TRUE(install::matches_nor(stamp, after, false));
        EXPECT_FALSE(install::matches_nor(stamp, after, true));
        EXPECT_FALSE(install::matches_nor(stamp, nor::stamp(sector_for(roles, '2', '0', "BOOT_A_LEFT=3"), roles), false));
        rebooted.back() = 'x';
        EXPECT_FALSE(install::matches_nor(stamp, nor::stamp(rebooted, roles), false));
        rebooted[0] ^= 1;
        EXPECT_THROW(nor::stamp(rebooted, roles), std::runtime_error);
        EXPECT_THROW(nor::stamp(std::string_view(initial).substr(0, SBK_LAB_ENV_BYTES), roles), std::runtime_error);
        EXPECT_THROW(nor::stamp(initial, {source == Slot::a ? Slot::b : Slot::a}), std::runtime_error);
    }
}

TEST(RaucInstallNor, ProposalChangesOnlyTargetAndKeepsExactSectorTail) {
    for (const auto source : {Slot::a, Slot::b}) {
        const slots::SlotRoles roles{source};
        auto initial = sector_for(roles, '2', '3');
        initial.back() = 'x';
        auto valid = sector_for(roles, '2', '0');
        const auto environment = [](const auto& bytes) { return std::string_view(bytes).substr(0, SBK_LAB_ENV_BYTES); };
        const auto proposal = nor::verify_proposal(initial, environment(valid), roles);
        EXPECT_EQ(proposal.before.source_attempts, 2U);
        EXPECT_EQ(proposal.before.target_attempts, 3U);
        valid.back() = 'x';
        EXPECT_EQ(proposal.after_sector, valid);
        EXPECT_EQ(proposal.after, nor::stamp(valid, roles));
        EXPECT_THROW(nor::verify_proposal(initial, environment(sector_for(roles, '3', '0')), roles), std::runtime_error);
        EXPECT_THROW(nor::verify_proposal(initial, environment(sector_for(roles, '2', '0', "changed")), roles), std::runtime_error);
        EXPECT_THROW(nor::verify_proposal(initial, environment(sector_for(roles, '2', '1')), roles), std::runtime_error);
        EXPECT_THROW(nor::verify_proposal(valid, environment(valid), roles), std::runtime_error);
    }
}

TEST(RaucInstallGuard, BootstrapIsBoundToTheProvisionedInitialImageAndAnUntriedBoot) {
    const auto active = digest('a');
    const auto initial = sector_for({Slot::a}, '2', '1');
    auto state = slots::variables(initial);
    install::Json proof{{"format", "sbk.edge.qemu.initial-last-good"}, {"version", 1},
                       {"source_slot", "A"}, {"image_sha256", active}};
    EXPECT_TRUE(guard::bootstrap_source(proof.dump(), 1, {Slot::a}, active, state));
    EXPECT_FALSE(guard::bootstrap_source(proof.dump(), 2, {Slot::a}, active, state));
    EXPECT_FALSE(guard::bootstrap_source(proof.dump(), 1, {Slot::b}, active, state));
    EXPECT_FALSE(guard::bootstrap_source(proof.dump(), 1, {Slot::a}, digest('b'), state));
    for (const auto* marker : {"SBK_TRIAL_OP", "SBK_CONFIRM_BOOT", "SBK_HEALTH_OP"}) {
        state[marker] = "old";
        EXPECT_FALSE(guard::bootstrap_source(proof.dump(), 1, {Slot::a}, active, state));
        state.erase(marker);
    }
    EXPECT_FALSE(guard::bootstrap_source("{\"version\":1," + proof.dump().substr(1), 1, {Slot::a}, active, state));
    proof["version"] = 2;
    EXPECT_FALSE(guard::bootstrap_source(proof.dump(), 1, {Slot::a}, active, state));
}

TEST(RaucInstallGuard, RequestMustBindTheNativeMtdRoleAndExactFullSectors) {
    const slots::SlotRoles role{Slot::b};
    const auto before = sector_for(role, '3', '1'), after = sector_for(role, '3', '0');
    guard::native::LinuxBootFacts boot;
    boot.mtd_major = 90;
    boot.mtd_minor = 0;
    boot.current_bootname = "B";
    sbk_lab_guard_request request{SBK_LAB_GUARD_MAGIC, SBK_LAB_GUARD_VERSION, SBK_LAB_ENV_OFFSET,
        SBK_LAB_ENV_BYTES, SBK_LAB_ERASE_BYTES, boot.mtd_major, boot.mtd_minor, {}, {}, {}};
    const auto old_hash = slots::hash(before.data(), before.size()), new_hash = slots::hash(after.data(), after.size());
    std::copy(old_hash.begin(), old_hash.end(), request.before_sha256);
    std::copy(new_hash.begin(), new_hash.end(), request.proposed_sector_sha256);
    std::memcpy(request.proposed, after.data(), sizeof(request.proposed));
    EXPECT_EQ(guard::guarded_proposal(request, boot, before, role).after_sector, after);
    auto changed = request;
    ++changed.minor_number;
    EXPECT_THROW(guard::guarded_proposal(changed, boot, before, role), std::runtime_error);
    changed = request;
    ++changed.bytes;
    EXPECT_THROW(guard::guarded_proposal(changed, boot, before, role), std::runtime_error);
    changed = request;
    changed.before_sha256[31] ^= 1U;
    EXPECT_THROW(guard::guarded_proposal(changed, boot, before, role), std::runtime_error);
    changed = request;
    changed.proposed_sector_sha256[31] ^= 1U;
    EXPECT_THROW(guard::guarded_proposal(changed, boot, before, role), std::runtime_error);
    boot.current_bootname = "A";
    EXPECT_THROW(guard::guarded_proposal(request, boot, before, role), std::runtime_error);
}

disarm::Intent make_disarm(install::Intent& proposed, bool already_disabled = false) {
    const slots::SlotRoles roles{proposed.source};
    proposed.nor_before = nor::stamp(sector_for(roles, '2', '0'), roles);
    const auto before = nor::stamp(sector_for(roles, '2', already_disabled ? '0' : '3'), roles);
    return disarm::bind(proposed, std::string(32, '1'), digest('a'), before);
}

TEST(RaucDisarmRecord, ExactDisabledReadbackBindsTheSameInstallIntent) {
    auto proposed = intent_for(Slot::b);
    const auto intent = make_disarm(proposed);
    const auto bytes = disarm::encode(intent);
    EXPECT_EQ(disarm::decode_intent(bytes), intent);
    EXPECT_FALSE(disarm::observe(bytes, intent.boot, intent.source, intent.after, false, false));
    EXPECT_FALSE(disarm::observe(bytes, intent.boot, proposed.target, intent.after, true, false));
    const auto receipt = disarm::observe(bytes, intent.boot, intent.source, intent.after, true, false);
    ASSERT_TRUE(receipt);
    EXPECT_EQ(disarm::decode_receipt(disarm::encode(*receipt)), receipt);
    const auto proposed_bytes = install::encode_intent(proposed);
    EXPECT_TRUE(disarm::permits_install(bytes, *receipt, proposed, proposed_bytes));
    EXPECT_FALSE(disarm::permits_install(bytes, *receipt, proposed, proposed_bytes + ' '));
    EXPECT_FALSE(disarm::matches(bytes + ' ', *receipt));
    proposed.inventory_sha256 = digest('b');
    EXPECT_FALSE(disarm::permits_install(bytes, *receipt, proposed, install::encode_intent(proposed)));
    auto unsupported = install::Json::parse(bytes);
    unsupported["version"] = 2;
    EXPECT_FALSE(disarm::decode_intent(unsupported.dump()));
}

TEST(RaucDisarmRecord, ReadbackAfterBootOnlyReconcilesAndCannotDispatchInstall) {
    auto proposed = intent_for();
    const auto intent = make_disarm(proposed);
    const auto bytes = disarm::encode(intent);
    const slots::SlotRoles roles{intent.source};
    const auto boot = "13000000-0000-0000-0000-000000000000";
    const auto post = nor::stamp(sector_for(roles, '1', '0'), roles);
    EXPECT_FALSE(disarm::observe(bytes, boot, roles.running, post, true, false));
    const auto recovered = disarm::observe(bytes, boot, roles.running, post, true, true);
    ASSERT_TRUE(recovered);
    EXPECT_EQ(recovered->outcome, disarm::DisarmReadback::disabled);
    EXPECT_FALSE(disarm::permits_install(bytes, *recovered, proposed, install::encode_intent(proposed)));
    const auto pre = nor::stamp(sector_for(roles, '1', '3'), roles);
    const auto unchanged = disarm::observe(bytes, boot, roles.running, pre, true, true);
    ASSERT_TRUE(unchanged);
    EXPECT_EQ(unchanged->outcome, disarm::DisarmReadback::unchanged);
    EXPECT_FALSE(disarm::observe(bytes, boot, roles.running, intent.after, true, true));
    EXPECT_FALSE(disarm::observe(bytes, boot, roles.running, nor::stamp(sector_for(roles, '1', '1'), roles), true, true));
}

struct ActivationFixture {
    install::Intent installed;
    install::Receipt installed_receipt;
    std::string before, after;
    activation::Intent intent;

    explicit ActivationFixture(Slot source = Slot::a) : installed(intent_for(source)) {
        const slots::SlotRoles roles{source};
        before = sector_for(roles, '2', '0');
        installed.nor_before = nor::stamp(before, roles);
        installed_receipt = *install::make_receipt(install::encode_intent(installed), observe(installed, installed.candidate_sha256), true, false);
        const auto expected = activation_guard::expected_state(installed, std::string(32, 'b'), slots::variables(before));
        after = seal_state(expected);
        intent = activation::bind(install::encode_intent(installed), install::encode_receipt(installed_receipt),
                                  std::string(32, 'b'), nor::activation_stamp(after, roles));
    }
};

TEST(RaucActivationRecord, BothDirectionsPreserveFallbackAndRequireExactInstallReceipt) {
    for (const auto from : {Slot::a, Slot::b}) {
        const ActivationFixture fixture(from);
        const slots::SlotRoles roles{from};
        const auto bytes = activation::encode(fixture.intent);
        EXPECT_EQ(activation::decode_intent(bytes), fixture.intent);
        const auto after = slots::variables(fixture.after);
        EXPECT_EQ(after.at("BOOT_ORDER"), std::string(roles.target().name) + ' ' + roles.source().name);
        EXPECT_EQ(after.at(roles.source().counter), "2");
        EXPECT_EQ(after.at(roles.target().counter), "1");
        EXPECT_EQ(after.at("SBK_TRIAL_GENERATION"), "1");
        EXPECT_EQ(after.at("UNRELATED"), "retained");
        EXPECT_TRUE(activation::bound(fixture.intent, install::encode_intent(fixture.installed), install::encode_receipt(fixture.installed_receipt)));
        EXPECT_FALSE(activation::bound(fixture.intent, install::encode_intent(fixture.installed) + ' ', install::encode_receipt(fixture.installed_receipt)));
        EXPECT_FALSE(activation::bound(fixture.intent, install::encode_intent(fixture.installed), install::encode_receipt(fixture.installed_receipt) + ' '));
        auto changed = fixture.installed_receipt;
        changed.recovered = true;
        EXPECT_THROW(activation::bind(install::encode_intent(fixture.installed), install::encode_receipt(changed),
                                     fixture.intent.operation, fixture.intent.after), std::runtime_error);
        const auto receipt = activation::observe(bytes, fixture.intent.boot, from, fixture.intent.after, true, false);
        ASSERT_TRUE(receipt);
        EXPECT_EQ(activation::decode_receipt(activation::encode(*receipt)), receipt);
        EXPECT_TRUE(activation::matches(bytes, *receipt));
        EXPECT_FALSE(activation::matches(bytes + ' ', *receipt));
        EXPECT_FALSE(activation::observe(bytes, fixture.intent.boot, from, fixture.intent.after, false, false));
        EXPECT_FALSE(activation::observe(bytes, fixture.intent.boot, fixture.installed.target, fixture.intent.after, true, false));
    }
}

TEST(RaucActivationRecord, RecoveryRecognizesTrialAndFallbackWithoutRegrant) {
    for (const auto from : {Slot::a, Slot::b}) {
        const ActivationFixture fixture(from);
        const slots::SlotRoles roles{from};
        const auto bytes = activation::encode(fixture.intent);
        const auto boot = "14000000-0000-0000-0000-000000000000";
        auto trial = slots::variables(fixture.after);
        trial.at(roles.target().counter) = "0";
        const auto trial_stamp = nor::activation_stamp(seal_state(trial), roles);
        EXPECT_FALSE(activation::observe(bytes, boot, fixture.installed.target, trial_stamp, true, false));
        auto receipt = activation::observe(bytes, boot, fixture.installed.target, trial_stamp, true, true);
        ASSERT_TRUE(receipt);
        EXPECT_EQ(receipt->outcome, activation::Readback::activated);
        EXPECT_TRUE(activation::matches(bytes, *receipt));
        EXPECT_FALSE(activation::observe(bytes, boot, from, trial_stamp, true, true));
        trial.at(roles.source().counter) = "1";
        const auto fallback = nor::activation_stamp(seal_state(trial), roles);
        receipt = activation::observe(bytes, boot, from, fallback, true, true);
        ASSERT_TRUE(receipt);
        EXPECT_EQ(receipt->outcome, activation::Readback::activated);
        EXPECT_FALSE(activation::observe(bytes, boot, fixture.installed.target, fallback, true, true));
        trial["UNRELATED"] = "changed";
        EXPECT_FALSE(activation::observe(bytes, boot, from, nor::activation_stamp(seal_state(trial), roles), true, true));
        const auto unchanged = nor::stamp(sector_for(roles, '1', '0'), roles);
        receipt = activation::observe(bytes, boot, from, unchanged, true, true);
        ASSERT_TRUE(receipt);
        EXPECT_EQ(receipt->outcome, activation::Readback::unchanged);
    }
}

TEST(RaucActivationRecord, ProposalRejectsUnrelatedChangesAndOldGenerationMarkers) {
    const ActivationFixture fixture;
    const auto env = std::string_view(fixture.after).substr(0, SBK_LAB_ENV_BYTES);
    EXPECT_EQ(activation_guard::proposal(fixture.installed, fixture.intent.operation, fixture.before, env), fixture.after);
    for (const auto* key : {"BOOT_A_LEFT", "BOOT_B_LEFT", "SBK_TRIAL_GENERATION", "SBK_TRIAL_OP", "UNRELATED"}) {
        auto state = slots::variables(fixture.after);
        state[key] = "0";
        const auto bad = seal_state(state);
        EXPECT_THROW(activation_guard::proposal(fixture.installed, fixture.intent.operation, fixture.before,
            std::string_view(bad).substr(0, SBK_LAB_ENV_BYTES)), std::runtime_error);
    }
    auto wire = install::Json::parse(activation::encode(fixture.intent));
    wire["version"] = 2;
    EXPECT_FALSE(activation::decode_intent(wire.dump()));
    wire["version"] = 1;
    wire["extra"] = 0;
    EXPECT_FALSE(activation::decode_intent(wire.dump()));
}

generation_source::View generation_view(const ActivationFixture& fixture) {
    const auto bytes = activation::encode(fixture.intent);
    const auto receipt = activation::observe(bytes, fixture.intent.boot, fixture.installed.source, fixture.intent.after, true, false).value();
    const journal::Entry installed{install::encode_intent(fixture.installed), fixture.installed, fixture.installed_receipt};
    const journal::ActivationEntry activated{bytes, fixture.intent, receipt};
    return generation_source::bind(installed, activated);
}

struct HealthFixture {
    std::string install_intent, install_receipt, activation_intent, health_intent, health_receipt;
    std::string boot, operation, sector, before_sector;
    Slot running;
    install::NorStamp nor;

    HealthFixture(const ActivationFixture& fixture, Slot current, unsigned char boot_seed = 2, unsigned version = 4) : running(current) {
        namespace update = sbk::edge::update;
        namespace channel = update::development;
        install_intent = install::encode_intent(fixture.installed);
        install_receipt = install::encode_receipt(fixture.installed_receipt);
        activation_intent = activation::encode(fixture.intent);
        update::Identity boot_id{}, op{};
        boot_id[0] = boot_seed;
        op[0] = static_cast<unsigned char>(boot_seed + 6U);
        const auto hex = slots::hs(boot_id);
        boot = hex.substr(0,8)+'-'+hex.substr(8,4)+'-'+hex.substr(12,4)+'-'+hex.substr(16,4)+'-'+hex.substr(20);
        operation = slots::hs(op);
        auto state = slots::variables(fixture.after);
        const slots::SlotRoles original{fixture.installed.source}, roles{current};
        state[original.target().counter] = "0";
        if (current == fixture.installed.source) { state[original.source().counter] = "1"; }
        before_sector = seal_state(state);
        state["BOOT_ORDER"] = std::string(roles.source().name) + ' ' + roles.target().name;
        state[roles.source().counter] = "3";
        state["SBK_HEALTH_OP"] = operation;
        state["SBK_HEALTH_BOOT"] = boot;
        sector = seal_state(state);
        nor = nor::stamp(sector, roles);
        update::Identity job{}; job.fill(0x11);
        update::Digest release{}; release.fill(current == fixture.installed.target ? 0x88 : 0x66);
        const update::TrialBinding binding{job, boot_id, release, {4}, {5}, {6}, 1, std::string(install::slot_name(current))};
        const channel::ConfirmationRequest request{{7}, boot_id, 1, channel::ConfirmationMethod::confirm, {1000, 1001}, 1500, 5, binding, op};
        const update::BackendObservation observed{binding, {}, {500, 501}, boot_id, {}, 500, 3, update::BackendPhase::trial, true, false};
        const channel::ConfirmationResponse admission{{9}, 1, channel::ConfirmationMethod::inspect, observed, {}};
        const install::Json context{{"request", channel::encode_confirmation_request(request)}, {"admission", channel::encode_confirmation_response(admission)},
            {"native_admission_sha256", digest('a')}, {"requester", {{"pid", 100}, {"birth", 200}, {"uid", 21005}, {"gid", 21005}}},
            {"health_reporter", std::string(32,'b')}, {"health_graph", digest('c')}, {"health_sequence", 5},
            {"health_sampled_ms", 900}, {"health_valid_until_ms", 1800}};
        install::Json value{{"format", "sbk.edge.nor-guard-lab-intent"}, {"version", version},
            {"action", "rauc-healthy-" + std::string(install::slot_name(current))}, {"operation", operation}, {"boot", boot},
            {"after", nor.sector_sha256}, {"context", context}, {"before", install::record::sha(before_sector)},
            {"issued_monotonic_ms", 1000}, {"issued_boottime_ms", 1001}, {"deadline_ms", 1500}, {"production_admission", false}};
        health_intent = value.dump() + '\n';
        for (const auto* key : {"before", "issued_monotonic_ms", "issued_boottime_ms", "deadline_ms", "production_admission"}) { value.erase(key); }
        value["format"] = "sbk.edge.nor-guard-lab-receipt";
        value.update(install::Json{{"resolved_by_readback", true}, {"child_quiesced", true}, {"completion_ack_used", false},
            {"effect_dispatches", 1}, {"observed_exit", 0}, {"reconciled", false}, {"install_authority", false}});
        health_receipt = value.dump() + '\n';
    }

    good::Evidence evidence() const { return {install_intent, install_receipt, activation_intent, health_intent, health_receipt}; }
};

void rebase_health(HealthFixture& health, const slots::Map& before) {
    const slots::SlotRoles roles{health.running};
    health.before_sector = seal_state(before);
    auto state = before;
    state["BOOT_ORDER"] = std::string(roles.source().name) + ' ' + roles.target().name;
    state.at(roles.source().counter) = "3";
    state["SBK_HEALTH_OP"] = health.operation;
    state["SBK_HEALTH_BOOT"] = health.boot;
    health.sector = seal_state(state);
    health.nor = nor::stamp(health.sector, roles);
    auto intent = install::Json::parse(health.health_intent), receipt = install::Json::parse(health.health_receipt);
    intent["before"] = install::record::sha(health.before_sector);
    intent["after"] = receipt["after"] = health.nor.sector_sha256;
    health.health_intent = intent.dump() + '\n'; health.health_receipt = receipt.dump() + '\n';
}

struct FallbackFixture {
    ActivationFixture installed;
    HealthFixture confirmed, recovered;
    std::string previous_good, before;

    explicit FallbackFixture(Slot source = Slot::a, unsigned remaining = 1)
        : installed(source), confirmed(installed, installed.installed.target, 2, 5), recovered(installed, source, 3, 5) {
        previous_good = good::encode(good::make(confirmed.evidence(), confirmed.running, confirmed.nor, 1, ""));
        auto state = slots::variables(confirmed.sector);
        const slots::SlotRoles roles{source};
        state.at(roles.target().counter) = "0";
        state.at(roles.source().counter) = std::to_string(remaining);
        rebase_health(recovered, state); before = recovered.before_sector;
    }
    fallback::Evidence evidence() const { return {previous_good, confirmed.evidence()}; }
    std::optional<fallback::Record> observation() const {
        return nor::observe_fallback(evidence(), before, recovered.boot, recovered.running);
    }
    good::Record completed() const {
        return good::make(recovered.evidence(), recovered.running, recovered.nor, 2, install::record::sha(previous_good));
    }
};

TEST(RaucFallbackObservation, BothDirectionsBindThePreviousHealthAndARealCounterTransition) {
    for (const auto source : {Slot::a, Slot::b}) {
        const FallbackFixture fixture(source);
        const auto observation = fixture.observation(); ASSERT_TRUE(observation);
        EXPECT_EQ(fallback::decode(fallback::encode(*observation)), observation);
        EXPECT_TRUE(fallback::bound(*observation, fixture.evidence()));
        EXPECT_EQ(observation->from, fixture.confirmed.running);
        EXPECT_EQ(observation->running, source);
        EXPECT_EQ(observation->source_sha256, fixture.installed.installed.source_sha256);
        EXPECT_EQ(observation->other_sha256, fixture.installed.installed.candidate_sha256);
        EXPECT_TRUE(fallback::permits_health_intent(*observation, fixture.evidence(), fixture.recovered.health_intent));
        EXPECT_TRUE(fallback::permits_last_good(*observation, fixture.evidence(), fixture.completed(), fixture.recovered.evidence()));
        EXPECT_FALSE(fallback::permits_health_intent(*observation, fixture.evidence(), fixture.confirmed.health_intent));
    }
}

TEST(RaucFallbackObservation, CandidateMustBeExhaustedAndSourceMustHaveConsumedAnAttempt) {
    for (const auto source : {Slot::a, Slot::b}) {
        const slots::SlotRoles roles{source};
        for (unsigned remaining = 0; remaining <= 3; ++remaining) {
            const FallbackFixture fixture(source, remaining);
            EXPECT_EQ(fixture.observation().has_value(), remaining < 2);
        }
        const FallbackFixture fixture(source);
        for (unsigned remaining = 1; remaining <= 3; ++remaining) {
            auto state = slots::variables(fixture.before); state.at(roles.target().counter) = std::to_string(remaining);
            EXPECT_FALSE(nor::observe_fallback(fixture.evidence(), seal_state(state), fixture.recovered.boot, source));
        }
    }
}

TEST(RaucFallbackObservation, RejectsSameBootWrongRoleAndIncompleteSector) {
    const FallbackFixture fixture;
    EXPECT_FALSE(nor::observe_fallback(fixture.evidence(), fixture.before, fixture.confirmed.boot, fixture.recovered.running));
    EXPECT_FALSE(nor::observe_fallback(fixture.evidence(), fixture.before, fixture.installed.installed.boot, fixture.recovered.running));
    EXPECT_FALSE(nor::observe_fallback(fixture.evidence(), fixture.before, fixture.recovered.boot, fixture.confirmed.running));
    EXPECT_FALSE(nor::observe_fallback(fixture.evidence(), fixture.before, fixture.recovered.boot, static_cast<Slot>(255)));
    EXPECT_FALSE(nor::observe_fallback(fixture.evidence(), std::string_view(fixture.before).substr(0, SBK_LAB_ENV_BYTES), fixture.recovered.boot, fixture.recovered.running));
}

TEST(RaucFallbackObservation, NeverNormalizesChangedMarkersOrderOrUnrelatedVariables) {
    const FallbackFixture fixture;
    for (const auto* key : {"SBK_HEALTH_OP", "SBK_HEALTH_BOOT", "SBK_TRIAL_OP", "SBK_TRIAL_BOOT", "SBK_TRIAL_GENERATION", "UNRELATED"}) {
        auto state = slots::variables(fixture.before); state[key] += "1";
        EXPECT_FALSE(nor::observe_fallback(fixture.evidence(), seal_state(state), fixture.recovered.boot, fixture.recovered.running)) << key;
    }
    auto state = slots::variables(fixture.before); state["SBK_UNAUTHORIZED"] = "extra";
    EXPECT_FALSE(nor::observe_fallback(fixture.evidence(), seal_state(state), fixture.recovered.boot, fixture.recovered.running));
    state = slots::variables(fixture.before); state["BOOT_ORDER"] = "A B";
    EXPECT_FALSE(nor::observe_fallback(fixture.evidence(), seal_state(state), fixture.recovered.boot, fixture.recovered.running));
}

TEST(RaucFallbackObservation, CrcPaddingAndTheFullSectorTailRemainProtected) {
    const FallbackFixture fixture;
    auto changed = fixture.before; changed[0] ^= 1;
    EXPECT_FALSE(nor::observe_fallback(fixture.evidence(), changed, fixture.recovered.boot, fixture.recovered.running));
    changed = fixture.before; changed.back() = '\0';
    EXPECT_FALSE(nor::observe_fallback(fixture.evidence(), changed, fixture.recovered.boot, fixture.recovered.running));
    std::vector<std::string> entries;
    for (const auto& [key, value] : slots::variables(fixture.before)) { entries.push_back(key + '=' + value); }
    entries.emplace_back("\0trailer", 8); // A correct CRC must not admit nonzero bytes after the terminator.
    EXPECT_FALSE(nor::observe_fallback(fixture.evidence(), seal_entries(entries), fixture.recovered.boot, fixture.recovered.running));
}

TEST(RaucFallbackObservation, CanonicalOrderingDoesNotReplaceTheExactHealthPreimage) {
    const FallbackFixture fixture;
    const auto original = fixture.observation(); ASSERT_TRUE(original);
    std::vector<std::string> entries;
    for (const auto& [key, value] : slots::variables(fixture.before)) { entries.push_back(key + '=' + value); }
    std::reverse(entries.begin(), entries.end());
    const auto reordered = nor::observe_fallback(fixture.evidence(), seal_entries(entries), fixture.recovered.boot, fixture.recovered.running);
    ASSERT_TRUE(reordered);
    EXPECT_EQ(reordered->restored_stable_sha256, original->restored_stable_sha256);
    EXPECT_NE(reordered->before.sector_sha256, original->before.sector_sha256);
    EXPECT_FALSE(fallback::permits_health_intent(*reordered, fixture.evidence(), fixture.recovered.health_intent));
}

TEST(RaucFallbackObservation, EveryPreviousReferenceAndImageRoleIsPartOfTheBinding) {
    const FallbackFixture fixture;
    const auto original = fixture.observation(); ASSERT_TRUE(original);
    for (unsigned field = 0; field < 9; ++field) {
        auto changed = *original;
        switch (field) {
        case 0: ++changed.generation; break;
        case 1: ++changed.previous_revision; break;
        case 2: changed.previous_sha256 = digest('f'); break;
        case 3: changed.install_sha256 = digest('f'); break;
        case 4: changed.activation_sha256 = digest('f'); break;
        case 5: changed.source_sha256 = digest('f'); break;
        case 6: changed.other_sha256 = digest('f'); break;
        case 7: changed.restored_stable_sha256 = digest('f'); break;
        default: changed.before.source_attempts = 2; break;
        }
        EXPECT_FALSE(fallback::bound(changed, fixture.evidence())) << field;
    }
    auto evidence = fixture.evidence(); const auto alias = fixture.previous_good + ' ';
    evidence.previous_good = alias; EXPECT_FALSE(fallback::bound(*original, evidence));
    auto broken = install::Json::parse(fixture.confirmed.health_receipt); broken["effect_dispatches"] = 0;
    const auto raw = broken.dump(); evidence = fixture.evidence(); evidence.previous_health.health_receipt = raw;
    EXPECT_FALSE(fallback::bound(*original, evidence));
}

TEST(RaucFallbackObservation, RejectsUnknownSchemaDuplicateFieldsAndRevisionOverflow) {
    const FallbackFixture fixture;
    const auto original = fixture.observation(); ASSERT_TRUE(original);
    const auto bytes = fallback::encode(*original);
    EXPECT_FALSE(fallback::decode(std::string(4097, ' ')));
    EXPECT_FALSE(fallback::decode("{\"version\":1," + bytes.substr(1)));
    for (const auto* key : {"format", "boot", "from_slot", "running_slot", "restored_stable_sha256"}) {
        auto value = install::Json::parse(bytes); value[key] = "foreign";
        EXPECT_FALSE(fallback::decode(value.dump())) << key;
    }
    for (const auto key : {"version", "generation", "previous_revision"}) {
        auto value = install::Json::parse(bytes); value[key] = 0;
        EXPECT_FALSE(fallback::decode(value.dump())) << key;
    }
    auto value = install::Json::parse(bytes); value["extra"] = true; EXPECT_FALSE(fallback::decode(value.dump()));
    value = install::Json::parse(bytes); value["version"] = 2; EXPECT_FALSE(fallback::decode(value.dump()));
    value = install::Json::parse(bytes); value["previous_revision"] = UINT32_MAX; EXPECT_FALSE(fallback::decode(value.dump()));
}

TEST(RaucFallbackObservation, RequiresTheCurrentBootReleaseAndPlannedHealthVersion) {
    const FallbackFixture fixture;
    const auto observation = fixture.observation(); ASSERT_TRUE(observation);
    auto value = install::Json::parse(fixture.recovered.health_intent); value["version"] = 4;
    EXPECT_FALSE(fallback::permits_health_intent(*observation, fixture.evidence(), value.dump()));
    value = install::Json::parse(fixture.recovered.health_intent); value["before"] = digest('f');
    EXPECT_FALSE(fallback::permits_health_intent(*observation, fixture.evidence(), value.dump()));
    namespace channel = sbk::edge::update::development;
    value = install::Json::parse(fixture.recovered.health_intent);
    auto repeated = *channel::decode_confirmation_request(value["context"]["request"].get<std::string>());
    repeated.operation = channel::decode_confirmation_request(install::Json::parse(fixture.confirmed.health_intent)["context"]["request"].get<std::string>())->operation;
    value["operation"] = fixture.confirmed.operation;
    value["context"]["request"] = channel::encode_confirmation_request(repeated);
    ASSERT_TRUE(install::record::parse(value.dump(), install::record::Kind::intent));
    EXPECT_FALSE(fallback::permits_health_intent(*observation, fixture.evidence(), value.dump()));
    for (bool change_job : {false, true}) {
        value = install::Json::parse(fixture.recovered.health_intent);
        auto request = *channel::decode_confirmation_request(value["context"]["request"].get<std::string>());
        auto admission = *channel::decode_confirmation_response(value["context"]["admission"].get<std::string>());
        if (change_job) { request.binding->job[0] ^= 1; } else { request.binding->release[0] ^= 1; }
        admission.observation->binding = *request.binding;
        value["context"]["request"] = channel::encode_confirmation_request(request);
        value["context"]["admission"] = channel::encode_confirmation_response(admission);
        ASSERT_TRUE(install::record::parse(value.dump(), install::record::Kind::intent));
        EXPECT_FALSE(fallback::permits_health_intent(*observation, fixture.evidence(), value.dump()));
    }
}

TEST(RaucFallbackObservation, CompletedRecoveryKeepsTheFailedCandidateDisabledAndThePreviousChain) {
    const FallbackFixture fixture;
    const auto observation = fixture.observation(); ASSERT_TRUE(observation);
    const auto completed = fixture.completed();
    ASSERT_TRUE(fallback::permits_last_good(*observation, fixture.evidence(), completed, fixture.recovered.evidence()));
    for (unsigned field = 0; field < 5; ++field) {
        auto changed = completed;
        switch (field) {
        case 0: ++changed.revision; break;
        case 1: changed.previous_sha256 = digest('f'); break;
        case 2: changed.health_receipt_sha256 = digest('f'); break;
        case 3: changed.nor.target_attempts = 1; break;
        default: changed.running = fixture.confirmed.running; break;
        }
        EXPECT_FALSE(fallback::permits_last_good(*observation, fixture.evidence(), changed, fixture.recovered.evidence())) << field;
    }
}

TEST(RaucFallbackObservation, DoesNotAuthorizeSwitchingBackToTheFailedCandidateInTheSameGeneration) {
    const FallbackFixture fixture;
    const auto current = good::encode(fixture.completed());
    const fallback::Evidence evidence{current, fixture.recovered.evidence()};
    auto state = slots::variables(fixture.recovered.sector);
    const slots::SlotRoles roles{fixture.recovered.running};
    state.at(roles.source().counter) = "0";
    state.at(roles.target().counter) = "1";
    EXPECT_FALSE(nor::observe_fallback(evidence, seal_state(state), "04000000-0000-0000-0000-000000000000", fixture.confirmed.running));
}

health_plan::Plan planned_health(const HealthFixture& health) {
    return health_plan::make(health.evidence(), health.running, nor::health_preimage_stamp(health.before_sector, {health.running}),
                             health.nor, 1, "");
}

health_plan::Observation planned_observation(const HealthFixture& health, const std::string& sector, std::string boot) {
    const auto plan = planned_health(health);
    health_plan::Observation out{std::move(boot), health.running, plan.expected.source_sha256, plan.expected.other_sha256,
                                nor::health_preimage_stamp(sector, {health.running}), {}};
    const auto state=slots::variables(sector);
    if (state.contains("SBK_HEALTH_OP")) { out.marker_operation=state.at("SBK_HEALTH_OP"); }
    if (state.contains("SBK_HEALTH_BOOT")) { out.marker_boot=state.at("SBK_HEALTH_BOOT"); }
    try { out.confirmed = nor::stamp(sector, {health.running}); } catch (const std::runtime_error&) {}
    return out;
}

TEST(RaucHealthPlan, BothDirectionsBindTheExactScopedIntentWithoutClaimingAReceipt) {
    for (const auto source : {Slot::a, Slot::b}) {
        const ActivationFixture fixture(source);
        for (const auto current : {fixture.installed.source, fixture.installed.target}) {
            const HealthFixture health(fixture, current);
            const auto plan = planned_health(health);
            EXPECT_EQ(health_plan::decode(health_plan::encode(plan)), plan);
            EXPECT_TRUE(health_plan::bound(plan, health.evidence()));
            EXPECT_NE(plan.expected.health_receipt_sha256, install::record::sha(health.health_receipt));
            auto unknown = install::Json::parse(health_plan::encode(plan));
            unknown["version"] = 2;
            EXPECT_FALSE(health_plan::decode(unknown.dump()));
            EXPECT_FALSE(health_plan::decode(std::string(4097, 'x')));
            auto wrong = health;
            wrong.health_intent += ' ';
            EXPECT_FALSE(health_plan::bound(plan, wrong.evidence()));
        }
    }
}

TEST(RaucHealthPlan, ReadbackSeparatesConfirmedNoEffectAndUnresolvedWithoutGrant) {
    const ActivationFixture fixture;
    const HealthFixture health(fixture, Slot::b);
    const auto plan = planned_health(health);
    const auto confirmed = planned_observation(health, health.sector, health.boot);
    const auto unchanged = planned_observation(health, health.before_sector, health.boot);
    EXPECT_EQ(health_plan::classify(plan, confirmed, true), health_plan::Readback::confirmed);
    EXPECT_EQ(health_plan::classify(plan, unchanged, true), health_plan::Readback::no_effect);
    EXPECT_EQ(health_plan::classify(plan, confirmed, false), health_plan::Readback::unresolved);
    auto changed = slots::variables(health.sector);
    changed["UNRELATED"] = "changed";
    EXPECT_EQ(health_plan::classify(plan, planned_observation(health, seal_state(changed), health.boot), true), health_plan::Readback::unresolved);
    auto wrong = confirmed;
    wrong.other_sha256 = digest('f');
    EXPECT_EQ(health_plan::classify(plan, wrong, true), health_plan::Readback::unresolved);
    wrong = confirmed; wrong.running = Slot::a;
    EXPECT_EQ(health_plan::classify(plan, wrong, true), health_plan::Readback::unresolved);
    wrong = confirmed; wrong.confirmed->sector_sha256 = digest('f');
    EXPECT_EQ(health_plan::classify(plan, wrong, true), health_plan::Readback::unresolved);
    EXPECT_FALSE(health_plan::resolve(plan, health.evidence(), unchanged, true));
}

TEST(RaucHealthPlan, HistoricalEffectAfterFallbackIsNotCurrentBootConfirmation) {
    for (const auto source : {Slot::a, Slot::b}) {
        const FallbackFixture fixture(source);
        const auto plan = planned_health(fixture.confirmed);
        auto actual = planned_observation(fixture.confirmed, fixture.before, fixture.recovered.boot);
        actual.running = fixture.recovered.running;
        EXPECT_EQ(health_plan::classify(plan, actual, true), health_plan::Readback::unresolved);
        actual.historical_confirmed = nor::historical_health_stamp(plan, fixture.before, actual.boot, actual.running);
        ASSERT_TRUE(actual.historical_confirmed);
        EXPECT_EQ(health_plan::classify(plan, actual, true), health_plan::Readback::historical_confirmed);
        EXPECT_EQ(health_plan::classify(plan, actual, false), health_plan::Readback::unresolved);
        auto evidence = fixture.confirmed.evidence(); evidence.health_receipt = {};
        const auto resolution = health_plan::resolve(plan, evidence, actual, true);
        ASSERT_TRUE(resolution);
        EXPECT_EQ(resolution->last_good.boot, fixture.confirmed.boot);
        EXPECT_EQ(resolution->last_good.running, fixture.confirmed.running);
        EXPECT_EQ(resolution->last_good.nor, fixture.confirmed.nor);
        EXPECT_NE(resolution->last_good.boot, actual.boot);
        EXPECT_NE(resolution->last_good.running, actual.running);
        const auto receipt = install::Json::parse(resolution->receipt);
        EXPECT_TRUE(receipt.at("reconciled").get<bool>());
        EXPECT_TRUE(receipt.at("observed_exit").is_null());
        EXPECT_FALSE(health_plan::resolve(plan, evidence, actual, false));
        EXPECT_THROW(health_plan::no_effect(fixture.confirmed.health_intent, plan, actual, true), std::runtime_error);
    }
}

TEST(RaucHealthPlan, HistoricalReadbackOnlyRestoresTheConsumedOtherCounter) {
    const FallbackFixture fixture;
    const auto plan = planned_health(fixture.confirmed);
    const auto& boot = fixture.recovered.boot;
    const auto running = fixture.recovered.running;
    const slots::SlotRoles planned{fixture.confirmed.running};
    for (const auto* key : {"SBK_HEALTH_OP", "SBK_HEALTH_BOOT", "SBK_TRIAL_OP", "SBK_TRIAL_BOOT", "UNRELATED"}) {
        auto state = slots::variables(fixture.before); state[key] = "changed";
        EXPECT_FALSE(nor::historical_health_stamp(plan, seal_state(state), boot, running)) << key;
    }
    for (const auto candidate : {1U, 2U, 3U}) {
        auto state = slots::variables(fixture.before); state.at(planned.source().counter) = std::to_string(candidate);
        EXPECT_FALSE(nor::historical_health_stamp(plan, seal_state(state), boot, running));
    }
    auto state = slots::variables(fixture.before);
    state.at(planned.target().counter) = std::to_string(plan.expected.nor.target_attempts);
    EXPECT_FALSE(nor::historical_health_stamp(plan, seal_state(state), boot, running));
    state = slots::variables(fixture.before); state.at("BOOT_ORDER") = "A B";
    EXPECT_FALSE(nor::historical_health_stamp(plan, seal_state(state), boot, running));
    auto bad = fixture.before; bad.back() ^= 1;
    EXPECT_FALSE(nor::historical_health_stamp(plan, bad, boot, running));
    bad = fixture.before; bad[0] ^= 1;
    EXPECT_FALSE(nor::historical_health_stamp(plan, bad, boot, running));
    EXPECT_FALSE(nor::historical_health_stamp(plan, fixture.before, fixture.confirmed.boot, running));
    EXPECT_FALSE(nor::historical_health_stamp(plan, fixture.before, boot, fixture.confirmed.running));
    EXPECT_FALSE(nor::historical_health_stamp(plan, fixture.before.substr(1), boot, running));
}

TEST(RaucHealthPlan, HistoricalClassifierStillRequiresExactImagesBootMarkersAndMeasuredReadback) {
    const FallbackFixture fixture;
    const auto plan = planned_health(fixture.confirmed);
    auto actual = planned_observation(fixture.confirmed, fixture.before, fixture.recovered.boot);
    actual.running = fixture.recovered.running;
    actual.historical_confirmed = nor::historical_health_stamp(plan, fixture.before, actual.boot, actual.running);
    ASSERT_TRUE(actual.historical_confirmed);
    for (unsigned field = 0; field < 9; ++field) {
        auto wrong = actual;
        switch (field) {
        case 0: wrong.image_sha256 = digest('f'); break;
        case 1: wrong.other_sha256 = digest('f'); break;
        case 2: wrong.boot = fixture.confirmed.boot; break;
        case 3: wrong.marker_operation = std::string(32, 'f'); break;
        case 4: wrong.marker_boot = fixture.recovered.boot; break;
        case 5: wrong.historical_confirmed->sector_sha256 = digest('f'); break;
        case 6: wrong.historical_confirmed->stable_sha256 = digest('f'); break;
        case 7: wrong.historical_confirmed->target_attempts = 0; break;
        case 8: wrong.historical_confirmed.reset(); break;
        }
        EXPECT_EQ(health_plan::classify(plan, wrong, true), health_plan::Readback::unresolved) << field;
    }
}

TEST(RaucHealthPlan, ASourceHealthEffectCannotAuthorizeASecondFallbackIntoTheFailedCandidate) {
    const FallbackFixture fixture;
    const auto plan = health_plan::make(fixture.recovered.evidence(), fixture.recovered.running,
        nor::health_preimage_stamp(fixture.before, {fixture.recovered.running}), fixture.recovered.nor,
        2, install::record::sha(fixture.previous_good));
    auto state = slots::variables(fixture.recovered.sector);
    const slots::SlotRoles source{fixture.recovered.running};
    state.at(source.source().counter) = "0";
    EXPECT_FALSE(nor::historical_health_stamp(plan, seal_state(state), "04000000-0000-0000-0000-000000000000", fixture.confirmed.running));
}

TEST(RaucHealthPlan, CrossSlotPredecessorNeedsTheWholeObservationAndExactPreimage) {
    const FallbackFixture fixture;
    const auto observation = fixture.observation(); ASSERT_TRUE(observation);
    const auto plan = health_plan::make(fixture.recovered.evidence(), fixture.recovered.running,
        nor::health_preimage_stamp(fixture.before, {fixture.recovered.running}), fixture.recovered.nor,
        2, install::record::sha(fixture.previous_good));
    EXPECT_FALSE(health_plan::follows(plan, fixture.previous_good, fixture.recovered.health_intent));
    EXPECT_TRUE(health_plan::follows(plan, fixture.previous_good, fixture.recovered.health_intent, observation, fixture.evidence()));
    auto bad = plan; bad.before.stable_sha256 = digest('f');
    EXPECT_FALSE(health_plan::follows(bad, fixture.previous_good, fixture.recovered.health_intent, observation, fixture.evidence()));
    bad = plan; bad.expected.revision = 3;
    EXPECT_FALSE(health_plan::follows(bad, fixture.previous_good, fixture.recovered.health_intent, observation, fixture.evidence()));
    auto wrong = *observation; wrong.restored_stable_sha256 = digest('f');
    EXPECT_FALSE(health_plan::follows(plan, fixture.previous_good, fixture.recovered.health_intent, wrong, fixture.evidence()));
    EXPECT_FALSE(health_plan::follows(plan, fixture.previous_good + ' ', fixture.recovered.health_intent, observation, fixture.evidence()));
}

TEST(RaucHealthPlan, RebootCanRecoverTheOriginalProofOnlyAfterMeasuredCounterConsumption) {
    for (const auto source : {Slot::a, Slot::b}) {
        const ActivationFixture fixture(source);
        for (const auto current : {fixture.installed.source, fixture.installed.target}) {
            const HealthFixture health(fixture, current);
            const auto plan = planned_health(health);
            auto state = slots::variables(health.sector);
            const slots::SlotRoles roles{current};
            state[roles.source().counter] = "2";
            const auto observed = planned_observation(health, seal_state(state), "16000000-0000-0000-0000-000000000000");
            auto evidence = health.evidence(); evidence.health_receipt = {};
            const auto recovered = health_plan::resolve(plan, evidence, observed, true);
            ASSERT_TRUE(recovered);
            EXPECT_EQ(recovered->last_good, plan.expected);
            EXPECT_EQ(recovered->last_good.boot, health.boot);
            EXPECT_EQ(recovered->last_good.nor.source_attempts, 3U);
            const auto receipt = install::record::parse(recovered->receipt, install::record::Kind::receipt);
            ASSERT_TRUE(receipt);
            EXPECT_EQ(receipt->at("reconciled"), true);
            EXPECT_TRUE(receipt->at("observed_exit").is_null());
            EXPECT_EQ(receipt->at("after"), plan.expected.nor.sector_sha256);
            EXPECT_NE(receipt->at("after"), observed.preimage.sector_sha256);
            const auto existing = health_plan::resolve(plan, health.evidence(), observed, true);
            ASSERT_TRUE(existing);
            EXPECT_EQ(existing->receipt, health.health_receipt);
            EXPECT_EQ(existing->last_good.health_receipt_sha256, install::record::sha(health.health_receipt));
            const auto no_consumption = planned_observation(health, health.sector, observed.boot);
            EXPECT_FALSE(health_plan::resolve(plan, evidence, no_consumption, true));
            state["SBK_HEALTH_OP"] = std::string(32, 'f');
            EXPECT_FALSE(health_plan::resolve(plan, evidence, planned_observation(health, seal_state(state), observed.boot), true));
        }
    }
}

TEST(RaucHealthPlan, UnchangedPreimageAcrossBootMustKeepEveryOtherVariableAndBothCounterBounds) {
    const ActivationFixture fixture;
    HealthFixture health(fixture, Slot::b);
    auto state = slots::variables(health.before_sector);
    state["BOOT_B_LEFT"] = "2";
    health.before_sector = seal_state(state);
    auto intent = install::Json::parse(health.health_intent);
    intent["before"] = install::record::sha(health.before_sector);
    health.health_intent = intent.dump() + '\n';
    const auto plan = planned_health(health);
    state["BOOT_B_LEFT"] = "1";
    const auto boot = "16000000-0000-0000-0000-000000000000";
    EXPECT_EQ(health_plan::classify(plan, planned_observation(health, seal_state(state), boot), true), health_plan::Readback::no_effect);
    EXPECT_EQ(health_plan::classify(plan, planned_observation(health, seal_state(state), health.boot), true), health_plan::Readback::unresolved);
    state["BOOT_A_LEFT"] = "1"; state["BOOT_B_LEFT"] = "2";
    EXPECT_EQ(health_plan::classify(plan, planned_observation(health, seal_state(state), boot), true), health_plan::Readback::unresolved);
    state["BOOT_B_LEFT"] = "1";
    state["BOOT_A_LEFT"] = "3";
    EXPECT_EQ(health_plan::classify(plan, planned_observation(health, seal_state(state), boot), true), health_plan::Readback::unresolved);
    state["BOOT_A_LEFT"] = "2"; state["BOOT_ORDER"] = "A B";
    EXPECT_EQ(health_plan::classify(plan, planned_observation(health, seal_state(state), boot), true), health_plan::Readback::unresolved);
}

TEST(RaucHealthPlan, AConflictingReceiptOrPlanCannotBeTurnedIntoLastGood) {
    const ActivationFixture fixture;
    const HealthFixture health(fixture, Slot::b);
    const auto plan = planned_health(health);
    const auto observed = planned_observation(health, health.sector, health.boot);
    auto receipt = install::Json::parse(health.health_receipt);
    receipt["observed_exit"] = 1;
    auto evidence = health.evidence(); const auto wrong_receipt = receipt.dump(); evidence.health_receipt = wrong_receipt;
    EXPECT_FALSE(health_plan::resolve(plan, evidence, observed, true));
    auto wrong = plan; wrong.expected.health_intent_sha256 = digest('f');
    EXPECT_FALSE(health_plan::resolve(wrong, health.evidence(), observed, true));
    wrong = plan; wrong.expected.previous_sha256 = digest('f');
    EXPECT_FALSE(health_plan::bound(wrong, health.evidence()));
    const auto duplicate = std::string("{\"version\":1,") + health_plan::encode(plan).substr(1);
    EXPECT_FALSE(health_plan::decode(duplicate));
}

TEST(RaucHealthPlan, PlannedNoEffectAllowsARealFallbackButDoesNotConfirmTheOtherSlot) {
    const ActivationFixture fixture;
    const HealthFixture health(fixture,Slot::b,2,5);
    const auto plan=planned_health(health);
    auto state=slots::variables(health.before_sector); state["BOOT_A_LEFT"]="1";
    auto actual=planned_observation(health,seal_state(state),"16000000-0000-0000-0000-000000000000");
    EXPECT_EQ(health_plan::classify(plan,actual,true),health_plan::Readback::unresolved);
    actual.running=Slot::a;
    EXPECT_EQ(health_plan::classify(plan,actual,true),health_plan::Readback::no_effect);
    const auto outcome=health_plan::no_effect(health.health_intent,plan,actual,true);
    EXPECT_TRUE(health_plan::matches_no_effect(health.health_intent,plan,outcome));
    EXPECT_EQ(outcome.at("boot"),health.boot);
    EXPECT_EQ(outcome.at("observation").at("boot"),actual.boot);
    EXPECT_EQ(outcome.at("observation").at("running_slot"),"A");
    EXPECT_EQ(outcome.at("observation").at("measurement_slot"),"B");
    EXPECT_FALSE(health_plan::resolve(plan,health.evidence(),actual,true));
}

TEST(RaucLastGood, ExactHealthEvidenceAndBootConsumptionArePinnedForBothDirections) {
    for (const auto from : {Slot::a, Slot::b}) {
        const ActivationFixture fixture(from);
        for (const auto running : {fixture.installed.source, fixture.installed.target}) {
            const HealthFixture health(fixture, running);
            const auto value = good::make(health.evidence(), running, health.nor, 1, "");
            EXPECT_EQ(good::decode(good::encode(value)), value);
            EXPECT_TRUE(good::bound(value, health.evidence()));
            EXPECT_TRUE(good::matches_boot(value, health.boot, running, health.nor));
            auto state = slots::variables(health.sector);
            const slots::SlotRoles roles{running};
            state[roles.source().counter] = "2";
            const auto cold = nor::stamp(seal_state(state), roles);
            EXPECT_TRUE(good::matches_boot(value, "16000000-0000-0000-0000-000000000000", running, cold));
            EXPECT_FALSE(good::matches_boot(value, health.boot, running, cold));
            EXPECT_FALSE(good::matches_boot(value, "16000000-0000-0000-0000-000000000000", running, health.nor));
            EXPECT_FALSE(good::matches_boot(value, health.boot, from == running ? fixture.installed.target : from, health.nor));
            state["UNRELATED"] = "changed";
            EXPECT_FALSE(good::matches_boot(value, "16000000-0000-0000-0000-000000000000", running, nor::stamp(seal_state(state), roles)));
            auto wrong = health;
            wrong.health_receipt += ' ';
            EXPECT_FALSE(good::bound(value, wrong.evidence()));
        }
    }
}

TEST(RaucLastGood, BrokenHealthAndUnknownVersionsCannotCreateAuthority) {
    const ActivationFixture fixture;
    const HealthFixture health(fixture, Slot::b);
    auto receipt = install::Json::parse(health.health_receipt);
    receipt["observed_exit"] = 1;
    auto wrong = health;
    wrong.health_receipt = receipt.dump();
    EXPECT_THROW(good::make(wrong.evidence(), Slot::b, health.nor, 1, ""), std::runtime_error);
    auto stamp = health.nor; stamp.source_attempts = 2;
    EXPECT_THROW(good::make(health.evidence(), Slot::b, stamp, 1, ""), std::runtime_error);
    auto value = good::make(health.evidence(), Slot::b, health.nor, 1, "");
    auto wire = install::Json::parse(good::encode(value));
    wire["version"] = 2;
    EXPECT_FALSE(good::decode(wire.dump()));
    wire["version"] = 1; wire["revision"] = 2;
    EXPECT_FALSE(good::decode(wire.dump()));
}

TEST(RaucGenerationSource, PhysicalImageOrderAndDigestPinBothSlotDirections) {
    for (const auto from : {Slot::a, Slot::b}) {
        const ActivationFixture fixture(from);
        const auto view = generation_view(fixture);
        EXPECT_EQ(view.images()[from == Slot::a ? 0U : 1U], fixture.installed.source_sha256);
        EXPECT_EQ(view.images()[from == Slot::a ? 1U : 0U], fixture.installed.candidate_sha256);
        EXPECT_EQ(view.binding().at("generation"), fixture.installed.generation);
        EXPECT_EQ(view.binding().at("activation_sha256"), install::record::sha(activation::encode(fixture.intent)));
        auto state = slots::variables(fixture.after);
        EXPECT_TRUE(generation_source::matches_markers(view, state));
        for (const auto* key : {"SBK_TRIAL_GENERATION", "SBK_TRIAL_OP", "SBK_TRIAL_BOOT"}) {
            auto wrong = state;
            wrong[key] = "wrong";
            EXPECT_FALSE(generation_source::matches_markers(view, wrong));
            wrong.erase(key);
            EXPECT_FALSE(generation_source::matches_markers(view, wrong));
        }
        auto changed = view;
        changed.installed.generation = 2;
        EXPECT_NE(changed.binding(), view.binding());
    }
}

TEST(RaucGenerationSource, InvalidInstalledOrActivationEvidenceCannotFeedHealth) {
    const ActivationFixture fixture;
    journal::Entry installed{install::encode_intent(fixture.installed), fixture.installed, fixture.installed_receipt};
    const auto bytes = activation::encode(fixture.intent);
    journal::ActivationEntry activated{bytes, fixture.intent,
        activation::observe(bytes, fixture.intent.boot, fixture.installed.source, fixture.intent.after, true, false)};
    EXPECT_NO_THROW(generation_source::bind(installed, activated));
    auto wrong = installed;
    wrong.receipt->recovered = true;
    EXPECT_THROW(generation_source::bind(wrong, activated), std::runtime_error);
    wrong = installed; wrong.receipt.reset();
    EXPECT_THROW(generation_source::bind(wrong, activated), std::runtime_error);
    auto other = activated;
    other.receipt.reset();
    EXPECT_THROW(generation_source::bind(installed, other), std::runtime_error);
    other = activated; other.intent.generation = 2;
    EXPECT_THROW(generation_source::bind(installed, other), std::runtime_error);
    other = activated; other.bytes += ' ';
    EXPECT_THROW(generation_source::bind(installed, other), std::runtime_error);
}

TEST(RaucGenerationSource, HealthReceiptMustCarryTheInstallJobBootAndRunningImage) {
    namespace update = sbk::edge::update;
    namespace channel = update::development;
    for (const auto from : {Slot::a, Slot::b}) {
        const ActivationFixture fixture(from);
        const auto view = generation_view(fixture);
        const auto running = fixture.installed.target;
        const auto slot = std::string(install::slot_name(running));
        const auto boot = "02000000-0000-0000-0000-000000000000";
        update::Identity job{}; job.fill(0x11);
        update::Digest release{}; release.fill(0x88);
        const update::TrialBinding binding{job, {2}, release, {4}, {5}, {6}, 1, slot};
        const channel::ConfirmationRequest request{{7}, {2}, 1, channel::ConfirmationMethod::confirm, {1000, 1001}, 1500, 5, binding, {8}};
        const update::BackendObservation observed{binding, {}, {500, 501}, {2}, {}, 500, 3, update::BackendPhase::trial, true, false};
        const channel::ConfirmationResponse admission{{9}, 1, channel::ConfirmationMethod::inspect, observed, {}};
        const install::Json context{{"request", channel::encode_confirmation_request(request)}, {"admission", channel::encode_confirmation_response(admission)},
            {"native_admission_sha256", digest('a')}, {"requester", {{"pid", 100}, {"birth", 200}, {"uid", 21005}, {"gid", 21005}}},
            {"health_reporter", std::string(32, 'b')}, {"health_graph", digest('c')}, {"health_sequence", 5},
            {"health_sampled_ms", 900}, {"health_valid_until_ms", 1800}};
        install::Json receipt{{"format", "sbk.edge.nor-guard-lab-receipt"}, {"version", 4}, {"action", "rauc-healthy-" + slot},
            {"operation", slots::hs(update::Identity{8})}, {"boot", boot}, {"after", digest('d')}, {"context", context},
            {"resolved_by_readback", true}, {"child_quiesced", true}, {"completion_ack_used", false}, {"effect_dispatches", 1},
            {"observed_exit", 0}, {"reconciled", false}, {"install_authority", false}};
        ASSERT_TRUE(generation_source::health_binding(view, receipt, boot, running));
        auto pending = receipt;
        pending["format"] = "sbk.edge.nor-guard-lab-intent";
        for (const auto* key : {"resolved_by_readback", "child_quiesced", "completion_ack_used", "effect_dispatches", "observed_exit", "reconciled", "install_authority"}) {
            pending.erase(key);
        }
        pending.update(install::Json{{"before", digest('e')}, {"issued_monotonic_ms", 1000}, {"issued_boottime_ms", 1001},
                                    {"deadline_ms", 1500}, {"production_admission", false}});
        EXPECT_TRUE(generation_source::health_binding(view, pending, boot, running, install::record::Kind::intent));
        EXPECT_FALSE(generation_source::health_binding(view, pending, boot, running));
        EXPECT_FALSE(generation_source::health_binding(view, receipt, fixture.installed.boot, running));
        EXPECT_FALSE(generation_source::health_binding(view, receipt, boot, from));
        auto fallback_request = request;
        fallback_request.binding->slot = install::slot_name(from);
        fallback_request.binding->release.fill(0x66);
        auto fallback_admission = admission;
        fallback_admission.observation->binding = *fallback_request.binding;
        auto fallback = receipt;
        fallback["action"] = "rauc-healthy-" + std::string(install::slot_name(from));
        fallback["context"]["request"] = channel::encode_confirmation_request(fallback_request);
        fallback["context"]["admission"] = channel::encode_confirmation_response(fallback_admission);
        EXPECT_TRUE(generation_source::health_binding(view, fallback, boot, from));
        auto wrong = view; wrong.installed.job = std::string(32, 'f');
        EXPECT_FALSE(generation_source::health_binding(wrong, receipt, boot, running));
        wrong = view; wrong.installed.candidate_sha256 = digest('f');
        EXPECT_FALSE(generation_source::health_binding(wrong, receipt, boot, running));
        receipt["context"]["health_valid_until_ms"] = 999;
        EXPECT_FALSE(generation_source::health_binding(view, receipt, boot, running));
    }
}

TEST(RaucInstallSlots, BothDirectionsBindToTheActualReadonlyRootDevice) {
    EXPECT_FALSE(slots::roles("/dev/vdb"));
    EXPECT_FALSE(slots::roles("C"));
    const auto a=slots::roles("A"), b=slots::roles("B");
    ASSERT_TRUE(a && b);
    EXPECT_STREQ(a->source().device,"/dev/vdb");
    EXPECT_STREQ(a->target().device,"/dev/vdc");
    EXPECT_STREQ(b->source().device,"/dev/vdc");
    EXPECT_STREQ(b->target().device,"/dev/vdb");
    sbk::edge::platform::linux::NorBootPolicy policy;
    policy.slots={{"slot-a","A","test-root-a"},{"slot-b","B","test-root-b"}};
    for (const auto& selected : {*a,*b}) {
        sbk::edge::platform::linux::LinuxBootFacts boot;
        boot.current_bootname=selected.source().name;
        boot.root_major=252;
        boot.root_minor=selected.running==Slot::a ? 16U : 32U;
        boot.root_serial=policy.slots[selected.current_index()].serial;
        const slots::DeviceIdentity source{boot.root_major,boot.root_minor,true,boot.root_serial};
        const slots::DeviceIdentity target{boot.root_major,selected.running==Slot::a ? 32U : 16U,false,
                                           policy.slots[1U-selected.current_index()].serial};
        EXPECT_TRUE(slots::matches_root(boot,policy,selected,source,target));
        auto changed_source=source;
        changed_source.readonly=false;
        EXPECT_FALSE(slots::matches_root(boot,policy,selected,changed_source,target));
        changed_source=source; changed_source.minor_number=target.minor_number;
        EXPECT_FALSE(slots::matches_root(boot,policy,selected,changed_source,target));
        auto changed_target=target;
        changed_target.readonly=true;
        EXPECT_FALSE(slots::matches_root(boot,policy,selected,source,changed_target));
        changed_target=target; changed_target.minor_number=source.minor_number;
        EXPECT_FALSE(slots::matches_root(boot,policy,selected,source,changed_target));
        changed_target=target; changed_target.serial="unrelated-writable-disk";
        EXPECT_FALSE(slots::matches_root(boot,policy,selected,source,changed_target));
        boot.current_bootname=selected.target().name;
        EXPECT_FALSE(slots::matches_root(boot,policy,selected,source,target));
    }
    EXPECT_EQ(slots::rauc_slots(*a),"[slot.rootfs.0]\ndevice=/dev/vdb\ntype=ext4\nbootname=A\nreadonly=true\n"
                                    "[slot.rootfs.1]\ndevice=/dev/vdc\ntype=ext4\nbootname=B\nreadonly=false\n");
    EXPECT_EQ(slots::rauc_slots(*b),"[slot.rootfs.0]\ndevice=/dev/vdb\ntype=ext4\nbootname=A\nreadonly=false\n"
                                    "[slot.rootfs.1]\ndevice=/dev/vdc\ntype=ext4\nbootname=B\nreadonly=true\n");
}

TEST(RaucInstallSlots, BootOrderAndCountersKeepTheWritableTargetDisabled) {
    const auto a=slots::roles("A"), b=slots::roles("B");
    ASSERT_TRUE(a && b);
    for (const auto& selected : {*a,*b}) {
        slots::Map state{{"BOOT_ORDER",std::string(selected.source().name)+' '+selected.target().name},
                         {selected.source().counter,"2"},{selected.target().counter,"0"}};
        EXPECT_TRUE(slots::target_disabled(state,selected));
        state[selected.target().counter]="1";
        EXPECT_FALSE(slots::target_disabled(state,selected));
        state[selected.target().counter]="0";
        state[selected.source().counter]="0";
        EXPECT_FALSE(slots::target_disabled(state,selected));
        state[selected.source().counter]="4";
        EXPECT_FALSE(slots::target_disabled(state,selected));
        state[selected.source().counter]="2";
        state["BOOT_ORDER"]=std::string(selected.target().name)+' '+selected.source().name;
        EXPECT_FALSE(slots::target_disabled(state,selected));
        state.erase(selected.target().counter);
        EXPECT_FALSE(slots::target_disabled(state,selected));
    }
}

TEST(RaucInstallRecord, ExactIntentAndReceiptRoundTripInBothSlotDirections) {
    for (const auto source : {Slot::a, Slot::b}) {
        auto intent = intent_for(source);
        intent.generation = source == Slot::a ? 1U : 2U;
        const auto bytes = install::encode_intent(intent);
        ASSERT_EQ(install::decode_intent(bytes), intent);

        const auto result = install::make_receipt(bytes, observe(intent, intent.candidate_sha256), true, false);
        ASSERT_TRUE(result);
        EXPECT_EQ(result->generation, intent.generation);
        EXPECT_EQ(result->outcome, Readback::installed);
        EXPECT_FALSE(result->recovered);
        EXPECT_TRUE(install::matches(bytes, *result));
        EXPECT_EQ(install::decode_receipt(install::encode_receipt(*result)), result);
    }
}

TEST(RaucInstallRecord, IntentRejectsBrokenScopeAndUnsupportedVersion) {
    const auto bytes = install::encode_intent(intent_for());
    const auto good = install::Json::parse(bytes);
    auto changed = good;
    changed["source_slot"] = changed["target_slot"];
    EXPECT_FALSE(install::decode_intent(changed.dump()));
    changed = good;
    changed["nor_before"]["target_attempts"] = 1;
    EXPECT_FALSE(install::decode_intent(changed.dump()));
    changed = good;
    changed["nor_before"]["source_attempts"] = 0;
    EXPECT_FALSE(install::decode_intent(changed.dump()));
    changed = good;
    changed["target_before_sha256"] = changed["candidate_sha256"];
    EXPECT_FALSE(install::decode_intent(changed.dump()));
    changed = good;
    changed["image_bytes"] = 1;
    EXPECT_FALSE(install::decode_intent(changed.dump()));
    changed = good;
    changed["version"] = 2;
    EXPECT_FALSE(install::decode_intent(changed.dump()));
    changed = good;
    changed["generation"] = 0;
    EXPECT_FALSE(install::decode_intent(changed.dump()));
    changed["generation"] = std::uint64_t{1} << 32;
    EXPECT_FALSE(install::decode_intent(changed.dump()));
}

TEST(RaucInstallRecord, ParserRejectsUnboundedInputDuplicateKeysAndUnknownFields) {
    const auto bytes = install::encode_intent(intent_for());
    EXPECT_FALSE(install::decode_intent(bytes + std::string(4096, ' ')));
    EXPECT_FALSE(install::decode_intent(bytes + '\0'));
    EXPECT_FALSE(install::decode_intent("\xef\xbb\xbf" + bytes));
    EXPECT_FALSE(install::decode_intent("{\"generation\":2," + bytes.substr(1)));
    auto changed = install::Json::parse(bytes);
    changed["extra"] = false;
    EXPECT_FALSE(install::decode_intent(changed.dump()));
    changed = install::Json::parse(bytes);
    changed["nor_before"]["source_attempts"] = true;
    EXPECT_FALSE(install::decode_intent(changed.dump()));
}

TEST(RaucInstallRecord, RecoveryDistinguishesPreimageCandidateAndPartialTarget) {
    const auto intent = intent_for(Slot::b);
    const auto bytes = install::encode_intent(intent);
    const auto preimage = observe(intent, intent.target_before_sha256);
    const auto candidate = observe(intent, intent.candidate_sha256);
    const auto partial = observe(intent, digest('b'));
    EXPECT_EQ(install::classify(intent, candidate, false), Readback::unverified);
    EXPECT_EQ(install::classify(intent, preimage, true), Readback::unchanged);
    EXPECT_EQ(install::classify(intent, candidate, true), Readback::installed);
    EXPECT_EQ(install::classify(intent, partial, true), Readback::partial);
    EXPECT_FALSE(install::make_receipt(bytes, candidate, false, true));
    EXPECT_FALSE(install::make_receipt(bytes, partial, true, true));
    EXPECT_FALSE(install::make_receipt(bytes, preimage, true, false));
    const auto resolved = install::make_receipt(bytes, preimage, true, true);
    ASSERT_TRUE(resolved);
    EXPECT_EQ(resolved->outcome, Readback::unchanged);
    EXPECT_TRUE(resolved->recovered);
    EXPECT_TRUE(install::matches(bytes, *resolved));
}

TEST(RaucInstallRecord, RecoveryAcrossBootRequiresJustSourceCounterConsumption) {
    const auto intent = intent_for();
    const auto bytes = install::encode_intent(intent);
    auto candidate = observe(intent, intent.candidate_sha256);
    candidate.boot = "13000000-0000-0000-0000-000000000000";
    EXPECT_EQ(install::classify(intent, candidate, true), Readback::inconsistent);
    candidate.nor.sector_sha256 = digest('b');
    EXPECT_EQ(install::classify(intent, candidate, true), Readback::inconsistent);
    --candidate.nor.source_attempts;
    EXPECT_EQ(install::classify(intent, candidate, true), Readback::installed);
    EXPECT_FALSE(install::make_receipt(bytes, candidate, true, false));
    const auto recovered = install::make_receipt(bytes, candidate, true, true);
    ASSERT_TRUE(recovered);
    EXPECT_TRUE(install::matches(bytes, *recovered));

    auto changed = candidate;
    changed.nor.stable_sha256 = digest('c');
    EXPECT_EQ(install::classify(intent, changed, true), Readback::inconsistent);
    changed = candidate;
    changed.running = intent.target;
    EXPECT_EQ(install::classify(intent, changed, true), Readback::inconsistent);
    changed = candidate;
    changed.nor.target_attempts = 1;
    EXPECT_EQ(install::classify(intent, changed, true), Readback::inconsistent);
    changed = candidate;
    changed.source_sha256 = digest('c');
    EXPECT_EQ(install::classify(intent, changed, true), Readback::inconsistent);
    changed = candidate;
    changed.boot = intent.boot;
    EXPECT_EQ(install::classify(intent, changed, true), Readback::inconsistent);
}

TEST(RaucInstallRecord, ReceiptPinsExactIntentBytesAndObservedOutcome) {
    auto intent = intent_for();
    const auto bytes = install::encode_intent(intent);
    const auto receipt = install::make_receipt(bytes, observe(intent, intent.candidate_sha256), true, false);
    ASSERT_TRUE(receipt);
    EXPECT_FALSE(install::matches(bytes + ' ', *receipt));
    intent.job = std::string(32, 'c');
    EXPECT_FALSE(install::matches(install::encode_intent(intent), *receipt));
    intent = intent_for();
    intent.release_sha256 = digest('e');
    EXPECT_FALSE(install::matches(install::encode_intent(intent), *receipt));
    auto changed = *receipt;
    ++changed.generation;
    EXPECT_FALSE(install::matches(bytes, changed));
    changed = *receipt;
    changed.observed.target_sha256 = digest('f');
    EXPECT_FALSE(install::matches(bytes, changed));
    auto wire = install::Json::parse(install::encode_receipt(*receipt));
    wire["outcome"] = "unchanged";
    EXPECT_FALSE(install::decode_receipt(wire.dump()));
}

class RaucInstallJournal : public ::testing::Test {
protected:
    void SetUp() override {
        char pattern[] = "/tmp/sbk-install-journal-XXXXXX";
        const auto* made = ::mkdtemp(pattern);
        ASSERT_NE(made, nullptr);
        root = made;
        directory = journal::Fd(::open(root.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
        ASSERT_GE(directory.get(), 0);
        open_lease();
    }

    void TearDown() override {
        lease.reset();
        directory.reset();
        if (!root.empty()) {
            std::error_code ignored;
            std::filesystem::remove_all(root, ignored);
        }
    }

    void open_lease() {
        lease.reset();
        lease = journal::Fd(::openat(directory.get(), "owner.lock", O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600));
        ASSERT_GE(lease.get(), 0);
        ASSERT_EQ(::flock(lease.get(), LOCK_EX | LOCK_NB), 0);
    }

    journal::Journal owner(journal::Journal::Cut cut = {}) {
        return {directory.get(), lease.get(), journal::DisarmPolicy::model_only, ::geteuid(), ::getegid(), std::move(cut)};
    }

    journal::Journal guarded_owner(journal::Journal::Cut cut = {}) {
        return {directory.get(), lease.get(), journal::DisarmPolicy::required, ::geteuid(), ::getegid(), std::move(cut)};
    }

    journal::Journal fallback_owner(journal::Journal::Cut cut = {}) {
        return {directory.get(), lease.get(), journal::DisarmPolicy::required, ::geteuid(), ::getegid(), std::move(cut),
            journal::FallbackPolicy::supported};
    }

    fallback_store::Journal observations(fallback_store::Journal::Cut cut = {}) {
        return {directory.get(), lease.get(), ::geteuid(), ::getegid(), std::move(cut)};
    }

    void publish_fallback_predecessor(const FallbackFixture& fixture) {
        publish_health(fixture.installed, fixture.confirmed);
        const auto recorded = guarded_owner().record_good(1, fixture.confirmed.boot, fixture.confirmed.running, fixture.confirmed.operation, fixture.confirmed.nor);
        ASSERT_EQ(recorded.bytes, fixture.previous_good);
    }

    void publish_recovered_health(const FallbackFixture& fixture) {
        put("healthy-" + fixture.recovered.operation + "-intent.json", fixture.recovered.health_intent);
        put("healthy-" + fixture.recovered.operation + "-receipt.json", fixture.recovered.health_receipt);
    }

    plan_store::Journal health_plans(plan_store::Journal::Cut cut = {}) {
        return {directory.get(), lease.get(), ::geteuid(), ::getegid(), std::move(cut)};
    }

    plan_store::Journal fallback_plans(plan_store::Journal::Cut cut = {}) {
        return {directory.get(), lease.get(), ::geteuid(), ::getegid(), std::move(cut), journal::FallbackPolicy::supported};
    }

    void publish_planned_predecessor(FallbackFixture& fixture) {
        fixture.confirmed.health_receipt = health_plan::expected_receipt(fixture.confirmed.health_intent);
        fixture.previous_good = good::encode(good::make(fixture.confirmed.evidence(), fixture.confirmed.running, fixture.confirmed.nor, 1, ""));
        publish_health(fixture.installed, fixture.confirmed);
        ASSERT_TRUE(std::filesystem::remove(root / ("healthy-" + fixture.confirmed.operation + "-receipt.json")));
        ASSERT_EQ(health_plans().prepare(planned_health(fixture.confirmed)), journal::Begin::published);
        (void)health_plans().publish_receipt(install::Json::parse(fixture.confirmed.health_receipt));
        ASSERT_EQ(guarded_owner().record_good(1, fixture.confirmed.boot, fixture.confirmed.running,
            fixture.confirmed.operation, fixture.confirmed.nor).bytes, fixture.previous_good);
    }

    void publish_installed(const ActivationFixture& fixture) {
        const auto owner = guarded_owner();
        const auto disarm = disarm::bind(fixture.installed, std::string(32, 'c'), digest('e'), fixture.installed.nor_before);
        ASSERT_EQ(owner.prepare_disarm(disarm, disarm.before), journal::DisarmBegin::already_disabled);
        (void)owner.complete_disarm(1, disarm.boot, disarm.source, disarm.after, true, false);
        ASSERT_EQ(owner.prepare(fixture.installed, observe(fixture.installed, fixture.installed.target_before_sha256)), journal::Begin::published);
        (void)owner.complete(1, observe(fixture.installed, fixture.installed.candidate_sha256), true, false);
    }

    void publish_health(const ActivationFixture& fixture, const HealthFixture& health) {
        publish_installed(fixture);
        const auto owner = guarded_owner();
        ASSERT_EQ(owner.prepare_activation(fixture.intent, fixture.intent.before), journal::Begin::published);
        (void)owner.complete_activation(1, fixture.intent.boot, fixture.installed.source, fixture.intent.after, true, false);
        put("healthy-" + health.operation + "-intent.json", health.health_intent);
        put("healthy-" + health.operation + "-receipt.json", health.health_receipt);
    }

    void publish_before_health(const ActivationFixture& fixture,const HealthFixture& health,bool include_intent=true) {
        publish_health(fixture,health);
        ASSERT_TRUE(std::filesystem::remove(root/("healthy-"+health.operation+"-receipt.json")));
        if (!include_intent) { ASSERT_TRUE(std::filesystem::remove(root/("healthy-"+health.operation+"-intent.json"))); }
    }

    void put(const std::string& name, std::string_view bytes) {
        std::ofstream stream(root / name, std::ios::binary);
        stream.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        stream.close();
        ASSERT_TRUE(stream);
        ASSERT_EQ(::chmod((root / name).c_str(), 0600), 0);
    }

    std::filesystem::path root;
    journal::Fd directory, lease;
};

TEST_F(RaucInstallJournal, ExistingWriterDoesNotSilentlyAcceptCrossSlotLastGoodOrAnUnannouncedObservation) {
    const FallbackFixture fixture;
    publish_health(fixture.installed, fixture.confirmed);
    (void)guarded_owner().record_good(1, fixture.confirmed.boot, fixture.confirmed.running, fixture.confirmed.operation, fixture.confirmed.nor);
    put("healthy-" + fixture.recovered.operation + "-intent.json", fixture.recovered.health_intent);
    put("healthy-" + fixture.recovered.operation + "-receipt.json", fixture.recovered.health_receipt);
    const auto observation = fixture.observation(); ASSERT_TRUE(observation);
    ASSERT_TRUE(fallback::permits_last_good(*observation, fixture.evidence(), fixture.completed(), fixture.recovered.evidence()));
    EXPECT_THROW(guarded_owner().record_good(1, fixture.recovered.boot, fixture.recovered.running, fixture.recovered.operation, fixture.recovered.nor), std::runtime_error);
    EXPECT_FALSE(std::filesystem::exists(root / "last-good-1-2.json"));
    put("fallback-1-03000000000000000000000000000000.json", fallback::encode(*observation));
    EXPECT_THROW(inventory::capture(directory.get(), lease.get(), {}, ::geteuid(), ::getegid(), inventory::FormatSet::guarded_install), std::runtime_error);
}

TEST_F(RaucInstallJournal, ObservationPublicationBlocksNextInstallUntilSourceHealthCommits) {
    const FallbackFixture fixture;
    publish_fallback_predecessor(fixture);
    const auto value = fixture.observation(); ASSERT_TRUE(value);
    EXPECT_EQ(observations().publish(*value), journal::Begin::published);
    EXPECT_EQ(observations().publish(*value), journal::Begin::already_recorded);
    EXPECT_EQ(observations().lookup(1, fixture.recovered.boot), value);
    EXPECT_THROW(guarded_owner().snapshot(), std::runtime_error);
    auto pending = fallback_owner().snapshot();
    EXPECT_TRUE(pending.fallback_pending);
    ASSERT_TRUE(pending.latest_good);
    EXPECT_EQ(pending.latest_good->bytes, fixture.previous_good);
    EXPECT_THROW(journal::next_generation(pending), std::runtime_error);
    publish_recovered_health(fixture);
    const auto recorded = fallback_owner().record_good(1, fixture.recovered.boot, fixture.recovered.running, fixture.recovered.operation, fixture.recovered.nor);
    EXPECT_EQ(recorded.bytes, good::encode(fixture.completed()));
    const auto ready = fallback_owner().snapshot();
    EXPECT_FALSE(ready.fallback_pending);
    EXPECT_EQ(journal::next_generation(ready), 2U);
    EXPECT_EQ(observations().publish(*value), journal::Begin::already_recorded);
}

TEST_F(RaucInstallJournal, PendingFallbackCannotBeBypassedByRenewingCandidateHealth) {
    const FallbackFixture fixture;
    publish_fallback_predecessor(fixture);
    const auto value = fixture.observation(); ASSERT_TRUE(value);
    (void)observations().publish(*value);
    const HealthFixture candidate(fixture.installed, fixture.confirmed.running, 4, 5);
    put("healthy-" + candidate.operation + "-intent.json", candidate.health_intent);
    put("healthy-" + candidate.operation + "-receipt.json", candidate.health_receipt);
    EXPECT_THROW(fallback_owner().record_good(1, candidate.boot, candidate.running, candidate.operation, candidate.nor), std::runtime_error);
    EXPECT_FALSE(std::filesystem::exists(root / "last-good-1-2.json"));
    EXPECT_TRUE(fallback_owner().snapshot().fallback_pending);
}

TEST_F(RaucInstallJournal, FallbackObservationIsImmutableAndItsPreviousHealthIsRechecked) {
    const FallbackFixture fixture;
    publish_fallback_predecessor(fixture);
    const auto value = fixture.observation(); ASSERT_TRUE(value);
    (void)observations().publish(*value);
    auto changed = *value; changed.before.sector_sha256 = digest('f');
    EXPECT_THROW(observations().publish(changed), std::runtime_error);
    auto receipt = install::Json::parse(fixture.confirmed.health_receipt); receipt["effect_dispatches"] = 0;
    put("healthy-" + fixture.confirmed.operation + "-receipt.json", receipt.dump());
    EXPECT_THROW(fallback_owner().snapshot(), std::runtime_error);
    put("healthy-" + fixture.confirmed.operation + "-receipt.json", fixture.confirmed.health_receipt);
    EXPECT_EQ(observations().lookup(1, fixture.recovered.boot), value);
}

TEST_F(RaucInstallJournal, ANewSourceBootCanSupersedeAnUnconsumedObservationWithoutRegrant) {
    const FallbackFixture fixture;
    publish_fallback_predecessor(fixture);
    const auto first = fixture.observation(); ASSERT_TRUE(first);
    (void)observations().publish(*first);
    auto repeated = *first; repeated.boot = "04000000-0000-0000-0000-000000000000";
    EXPECT_THROW(observations().publish(repeated), std::runtime_error);
    auto state = slots::variables(fixture.before);
    const slots::SlotRoles roles{fixture.recovered.running}; state.at(roles.source().counter) = "0";
    HealthFixture later(fixture.installed, fixture.recovered.running, 4, 5);
    rebase_health(later, state);
    const auto next = nor::observe_fallback(fixture.evidence(), later.before_sector, later.boot, later.running); ASSERT_TRUE(next);
    EXPECT_EQ(observations().publish(*next), journal::Begin::published);
    publish_recovered_health(fixture);
    EXPECT_THROW(fallback_owner().record_good(1, fixture.recovered.boot, fixture.recovered.running, fixture.recovered.operation, fixture.recovered.nor), std::runtime_error);
    // Remove the rejected synthetic receipt before the valid later-boot fixture.
    std::filesystem::remove(root / ("healthy-" + fixture.recovered.operation + "-intent.json"));
    std::filesystem::remove(root / ("healthy-" + fixture.recovered.operation + "-receipt.json"));
    put("healthy-" + later.operation + "-intent.json", later.health_intent);
    put("healthy-" + later.operation + "-receipt.json", later.health_receipt);
    const auto completed = fallback_owner().record_good(1, later.boot, later.running, later.operation, later.nor);
    EXPECT_EQ(completed.value.revision, 2U);
    EXPECT_EQ(completed.value.previous_sha256, install::record::sha(fixture.previous_good));
    EXPECT_FALSE(fallback_owner().snapshot().fallback_pending);
    EXPECT_EQ(observations().lookup(1, fixture.recovered.boot), first);
    EXPECT_EQ(observations().lookup(1, later.boot), next);
    EXPECT_FALSE(std::filesystem::exists(root / "last-good-1-3.json"));
}

TEST_F(RaucInstallJournal, ReaderRejectsTwoFallbackBootsThatClaimTheSameConsumedCounter) {
    const FallbackFixture fixture;
    publish_fallback_predecessor(fixture);
    const auto first = fixture.observation(); ASSERT_TRUE(first);
    (void)observations().publish(*first);
    auto duplicate = *first; duplicate.boot = "04000000-0000-0000-0000-000000000000";
    put(fallback::name(duplicate.generation, duplicate.boot), fallback::encode(duplicate));
    EXPECT_THROW(fallback_owner().snapshot(), std::runtime_error);
}

TEST_F(RaucInstallJournal, LostOwnerLeaseBeforeObservationLinkCannotPublish) {
    const FallbackFixture fixture;
    publish_fallback_predecessor(fixture);
    const auto value = fixture.observation(); ASSERT_TRUE(value);
    EXPECT_THROW(observations([&](auto step) {
        if (step == atomic_file::Step::file_synced) {
            std::filesystem::rename(root / "owner.lock", root / "old-owner.lock");
            put("owner.lock", "");
        }
    }).publish(*value), std::runtime_error);
    EXPECT_FALSE(std::filesystem::exists(root / fallback::name(1, fixture.recovered.boot)));
    std::filesystem::remove(root / "owner.lock"); std::filesystem::rename(root / "old-owner.lock", root / "owner.lock");
    EXPECT_FALSE(fallback_owner().snapshot().fallback_pending);
}

TEST_F(RaucInstallJournal, UnsafeObservationPermissionsCannotBeAcceptedByAnIdempotentPublish) {
    const FallbackFixture fixture;
    publish_fallback_predecessor(fixture);
    const auto value = fixture.observation(); ASSERT_TRUE(value);
    (void)observations().publish(*value);
    ASSERT_EQ(::chmod((root / fallback::name(1, fixture.recovered.boot)).c_str(), 0644), 0);
    EXPECT_THROW(observations().publish(*value), std::runtime_error);
    EXPECT_THROW(observations().lookup(1, fixture.recovered.boot), std::runtime_error);
}

TEST_F(RaucInstallJournal, RecoveredSourceCanColdBootThenStartTheNextInstallGeneration) {
    const FallbackFixture fixture;
    publish_fallback_predecessor(fixture);
    const auto value = fixture.observation(); ASSERT_TRUE(value);
    (void)observations().publish(*value); publish_recovered_health(fixture);
    const auto recovered = fallback_owner().record_good(1, fixture.recovered.boot, fixture.recovered.running, fixture.recovered.operation, fixture.recovered.nor);
    auto state = slots::variables(fixture.recovered.sector);
    const slots::SlotRoles roles{fixture.recovered.running}; state.at(roles.source().counter) = "2";
    HealthFixture cold(fixture.installed, fixture.recovered.running, 4, 5); rebase_health(cold, state);
    put("healthy-" + cold.operation + "-intent.json", cold.health_intent);
    put("healthy-" + cold.operation + "-receipt.json", cold.health_receipt);
    const auto confirmed = fallback_owner().record_good(1, cold.boot, cold.running, cold.operation, cold.nor);
    EXPECT_EQ(confirmed.value.revision, 3U);
    EXPECT_EQ(confirmed.value.previous_sha256, install::record::sha(recovered.bytes));
    auto next = intent_for(cold.running);
    next.generation = 2; next.boot = cold.boot; next.job = std::string(32, 'f');
    next.source_sha256 = confirmed.value.source_sha256; next.target_before_sha256 = confirmed.value.other_sha256;
    next.candidate_sha256 = digest('e'); next.nor_before = cold.nor;
    const auto disabled = disarm::bind(next, std::string(32, 'c'), install::record::sha(confirmed.bytes), cold.nor);
    EXPECT_EQ(fallback_owner().prepare_disarm(disabled, cold.nor), journal::DisarmBegin::already_disabled);
    (void)fallback_owner().complete_disarm(2, cold.boot, cold.running, cold.nor, true, false);
    EXPECT_EQ(fallback_owner().prepare(next, observe(next, next.target_before_sha256)), journal::Begin::published);
}

TEST_F(RaucInstallJournal, FallbackRecordNameAndClosedNamespaceAreValidatedBeforeRead) {
    const FallbackFixture fixture;
    publish_fallback_predecessor(fixture);
    const auto value = fixture.observation(); ASSERT_TRUE(value);
    EXPECT_FALSE(fallback::leaf("fallback-01-03000000000000000000000000000000.json"));
    EXPECT_FALSE(fallback::leaf("fallback-1-../../foreign.json"));
    EXPECT_FALSE(fallback::leaf("fallback-1-03000000000000000000000000000000.next"));
    EXPECT_FALSE(fallback::leaf("fallback-0-03000000000000000000000000000000.json"));
    const auto correct = fallback::name(1, fixture.recovered.boot);
    const auto parsed = fallback::leaf(correct); ASSERT_TRUE(parsed);
    EXPECT_EQ(parsed->generation, 1U); EXPECT_EQ(parsed->boot, fixture.recovered.boot);
    put("fallback-1-04000000000000000000000000000000.json", fallback::encode(*value));
    EXPECT_THROW(fallback_owner().snapshot(), std::runtime_error);
}

TEST_F(RaucInstallJournal, ObservationReservesStartupAndHealthSpaceBeforeLinking) {
    const FallbackFixture fixture;
    publish_fallback_predecessor(fixture);
    while (fallback_owner().snapshot().entries < journal::native_health_ready_entries) {
        const auto count = fallback_owner().snapshot().entries;
        put("quota-" + std::to_string(count) + ".json", "{}"); // Capacity-only fixture, not a complete native inventory.
    }
    const auto value = fixture.observation(); ASSERT_TRUE(value);
    EXPECT_THROW(observations().publish(*value), std::runtime_error);
    EXPECT_FALSE(std::filesystem::exists(root / fallback::name(1, fixture.recovered.boot)));
}

class RaucFallbackPublicationCut : public RaucInstallJournal, public ::testing::WithParamInterface<atomic_file::Step> {};
TEST_P(RaucFallbackPublicationCut, OnlyCompleteObservationsBecomeVisibleAndCanBeSynchronized) {
    const FallbackFixture fixture;
    publish_fallback_predecessor(fixture);
    const auto value = fixture.observation(); ASSERT_TRUE(value);
    const auto cut = GetParam();
    EXPECT_THROW(observations([&](auto step) { if (step == cut) { throw std::runtime_error("observation cut"); } }).publish(*value), std::runtime_error);
    const bool linked = cut == atomic_file::Step::linked || cut == atomic_file::Step::directory_synced;
    EXPECT_EQ(std::filesystem::exists(root / fallback::name(1, fixture.recovered.boot)), linked);
    EXPECT_EQ(observations().publish(*value), linked ? journal::Begin::already_recorded : journal::Begin::published);
    EXPECT_EQ(observations().lookup(1, fixture.recovered.boot), value);
    EXPECT_TRUE(fallback_owner().snapshot().fallback_pending);
}
INSTANTIATE_TEST_SUITE_P(AtomicObservation,RaucFallbackPublicationCut,::testing::Values(
    atomic_file::Step::opened,atomic_file::Step::body_started,atomic_file::Step::written,
    atomic_file::Step::file_synced,atomic_file::Step::linked,atomic_file::Step::directory_synced));

TEST_F(RaucInstallJournal, DisarmMustBeDurableAndBindInstallBeforeFirstDispatch) {
    auto proposed = intent_for(Slot::b);
    const auto disarm = make_disarm(proposed);
    const auto active = guarded_owner();
    EXPECT_THROW(active.prepare(proposed, observe(proposed, proposed.target_before_sha256)), std::runtime_error);
    EXPECT_THROW(active.prepare_disarm(disarm, disarm.after), std::runtime_error);
    EXPECT_EQ(active.prepare_disarm(disarm, disarm.before), journal::DisarmBegin::write_required);
    EXPECT_EQ(active.prepare_disarm(disarm, disarm.before), journal::DisarmBegin::already_recorded);
    EXPECT_THROW(active.prepare(proposed, observe(proposed, proposed.target_before_sha256)), std::runtime_error);
    EXPECT_THROW(active.complete_disarm(1, disarm.boot, disarm.source, disarm.after, false, false), std::runtime_error);
    const auto proof = active.complete_disarm(1, disarm.boot, disarm.source, disarm.after, true, false);
    const auto latest_disarm = guarded_owner().latest_disarm();
    ASSERT_TRUE(latest_disarm);
    EXPECT_EQ(latest_disarm->receipt, proof);
    auto different = proposed;
    different.bundle_sha256 = digest('e');
    EXPECT_THROW(active.prepare(different, observe(different, different.target_before_sha256)), std::runtime_error);
    EXPECT_EQ(active.prepare(proposed, observe(proposed, proposed.target_before_sha256)), journal::Begin::published);
    EXPECT_EQ(active.prepare(proposed, observe(proposed, proposed.target_before_sha256)), journal::Begin::already_recorded);
    EXPECT_EQ(active.complete(1, observe(proposed, proposed.candidate_sha256), true, false).outcome, Readback::installed);

    auto next = intent_for(Slot::a);
    next.generation = 2;
    next.boot = "15000000-0000-0000-0000-000000000000";
    const auto noop = make_disarm(next, true);
    EXPECT_THROW(active.prepare(next, observe(next, next.target_before_sha256)), std::runtime_error);
    EXPECT_THROW(active.prepare_disarm(noop, noop.before), std::runtime_error);
    ASSERT_TRUE(active.latest());
    EXPECT_EQ(active.latest()->intent.generation, 1U);
}

TEST_F(RaucInstallJournal, DisarmRecoveryRecordsReadbackAndDoesNotRegrantAfterBoot) {
    auto proposed = intent_for();
    const auto disarm = make_disarm(proposed);
    EXPECT_EQ(guarded_owner().prepare_disarm(disarm, disarm.before), journal::DisarmBegin::write_required);
    EXPECT_THROW(guarded_owner([](auto step) { if (step == journal::PublishStep::file_synced) { throw std::runtime_error("cut"); } })
        .complete_disarm(1, disarm.boot, disarm.source, disarm.after, true, false), std::runtime_error);
    const auto fresh = nor::stamp(sector_for({disarm.source}, '1', '0'), {disarm.source});
    const auto observed = guarded_owner().complete_disarm(1, "13000000-0000-0000-0000-000000000000", disarm.source, fresh, true, true);
    EXPECT_TRUE(observed.recovered);
    EXPECT_EQ(observed.outcome, disarm::DisarmReadback::disabled);
    EXPECT_FALSE(std::filesystem::exists(root / "disarm-1-receipt.next"));
    EXPECT_EQ(guarded_owner().prepare_disarm(disarm, disarm.before), journal::DisarmBegin::already_recorded);
    EXPECT_THROW(guarded_owner().prepare(proposed, observe(proposed, proposed.target_before_sha256)), std::runtime_error);
}

TEST_F(RaucInstallJournal, InstallReaderRejectsOnDiskDisarmWithMissingOrMismatchedEvidence) {
    auto proposed = intent_for();
    const auto disarm = make_disarm(proposed);
    put("install-1-intent.json", install::encode_intent(proposed));
    EXPECT_THROW(guarded_owner().latest(), std::runtime_error);
    put("disarm-1-intent.json", disarm::encode(disarm));
    EXPECT_THROW(guarded_owner().latest(), std::runtime_error);
    EXPECT_THROW(owner().latest(), std::runtime_error);
    const auto receipt = disarm::observe(disarm::encode(disarm), disarm.boot, disarm.source, disarm.after, true, false);
    ASSERT_TRUE(receipt);
    auto wrong = *receipt;
    wrong.intent_sha256 = digest('e');
    put("disarm-1-receipt.json", disarm::encode(wrong));
    EXPECT_THROW(guarded_owner().latest(), std::runtime_error);
    put("disarm-1-receipt.json", disarm::encode(*receipt));
    put("install-1-intent.json", install::encode_intent(proposed) + ' ');
    EXPECT_THROW(guarded_owner().latest(), std::runtime_error);
    put("install-1-intent.json", install::encode_intent(proposed));
    const auto latest = guarded_owner().latest();
    ASSERT_TRUE(latest);
    EXPECT_EQ(latest->intent, proposed);
}

TEST_F(RaucInstallJournal, SerializesGenerationsAndPinsBothDirectionsAfterReopen) {
    auto initial = intent_for();
    auto next = intent_for(Slot::b);
    next.generation = 2;
    next.job = std::string(32, 'b');
    next.release_sha256 = digest('e');
    next.source_sha256 = initial.candidate_sha256;
    next.target_before_sha256 = initial.source_sha256;
    next.candidate_sha256 = digest('f');
    {
        auto current = owner();
        EXPECT_FALSE(current.latest());
        EXPECT_ANY_THROW(current.prepare(next, observe(next, next.target_before_sha256)));
        ASSERT_EQ(current.prepare(initial, observe(initial, initial.target_before_sha256)), journal::Begin::published);
        EXPECT_EQ(current.prepare(initial, observe(initial, initial.target_before_sha256)), journal::Begin::already_recorded);
        EXPECT_ANY_THROW(current.prepare(next, observe(next, next.target_before_sha256)));
        const auto measured = observe(initial, initial.candidate_sha256);
        EXPECT_ANY_THROW(current.complete(1, measured, false, false));
        EXPECT_EQ(current.complete(1, measured, true, false).outcome, Readback::installed);
    }
    open_lease();
    const auto state = owner().latest();
    ASSERT_TRUE(state && state->receipt);
    EXPECT_EQ(state->intent, initial);
    ASSERT_EQ(owner().prepare(next, observe(next, next.target_before_sha256)), journal::Begin::published);
    EXPECT_ANY_THROW(owner().complete(2, observe(next, digest('a')), true, true));
    EXPECT_FALSE(owner().latest()->receipt);
    const auto result = owner().complete(2, observe(next, next.candidate_sha256), true, false);
    EXPECT_EQ(result.generation, 2U);
    EXPECT_EQ(owner().complete(2, result.observed, true, false), result);
    EXPECT_ANY_THROW(owner().complete(2, result.observed, true, true));
}

TEST_F(RaucInstallJournal, LeavesPartialTargetPendingAndRecordsUnchangedWithoutGrant) {
    const auto intent = intent_for(Slot::b);
    const auto preimage = observe(intent, intent.target_before_sha256);
    ASSERT_EQ(owner().prepare(intent, preimage), journal::Begin::published);
    EXPECT_ANY_THROW(owner().complete(1, observe(intent, digest('e')), true, true));
    EXPECT_FALSE(std::filesystem::exists(root / "install-1-receipt.json"));
    EXPECT_EQ(owner().prepare(intent, preimage), journal::Begin::already_recorded);
    EXPECT_EQ(owner().complete(1, preimage, true, true).outcome, Readback::unchanged);
    auto retry = intent;
    ++retry.generation;
    EXPECT_EQ(owner().prepare(retry, preimage), journal::Begin::published);
}

TEST_F(RaucInstallJournal, RejectsUnsafeLeaseAndNonRegularRecord) {
    journal::Fd other(::openat(directory.get(), "owner.lock", O_RDWR | O_CLOEXEC | O_NOFOLLOW));
    ASSERT_GE(other.get(), 0);
    EXPECT_ANY_THROW(journal::Journal(directory.get(), other.get(), journal::DisarmPolicy::model_only, ::geteuid(), ::getegid()));
    ASSERT_EQ(::mkfifo((root / "install-1-intent.json").c_str(), 0600), 0);
    EXPECT_ANY_THROW(owner().latest());
}

TEST_F(RaucInstallJournal, RejectsForeignStagingAndCorruptHistoryWithoutReplacingBytes) {
    auto intent = intent_for();
    const auto preimage = observe(intent, intent.target_before_sha256);
    auto foreign = intent;
    foreign.job = std::string(32, 'b');
    put("install-1-intent.next", install::encode_intent(foreign));
    EXPECT_ANY_THROW(owner().prepare(intent, preimage));
    EXPECT_TRUE(std::filesystem::exists(root / "install-1-intent.next"));
    EXPECT_FALSE(std::filesystem::exists(root / "install-1-intent.json"));
    ASSERT_TRUE(std::filesystem::remove(root / "install-1-intent.next"));
    put("install-01-intent.json", install::encode_intent(intent));
    EXPECT_ANY_THROW(owner().latest());
    ASSERT_TRUE(std::filesystem::remove(root / "install-01-intent.json"));
    put("install-1-intent.json", install::encode_intent(intent));
    auto wrong = install::make_receipt(install::encode_intent(foreign), observe(intent, intent.candidate_sha256), true, false);
    ASSERT_TRUE(wrong);
    put("install-1-receipt.json", install::encode_receipt(*wrong));
    EXPECT_ANY_THROW(owner().latest());
}

TEST_F(RaucInstallJournal, ReservesSpaceForReceiptBeforePublishingIntent) {
    for (std::size_t index = 0; index < journal::max_entries - 2; ++index) {
        put("legacy-" + std::to_string(index), "fixture");
    }
    const auto intent = intent_for();
    EXPECT_ANY_THROW(owner().prepare(intent, observe(intent, intent.target_before_sha256)));
    EXPECT_FALSE(std::filesystem::exists(root / "install-1-intent.json"));
}

TEST_F(RaucInstallJournal, FreshAdmissionAfterRebootCanReplaceOnlySameUnpublishedScope) {
    const auto original = intent_for();
    const auto cut = [](journal::PublishStep step) {
        if (step == journal::PublishStep::file_synced) { throw std::runtime_error("simulated interruption"); }
    };
    EXPECT_ANY_THROW(owner(cut).prepare(original, observe(original, original.target_before_sha256)));
    open_lease();
    auto fresh = original;
    fresh.boot = "13000000-0000-0000-0000-000000000000";
    fresh.nor_before.sector_sha256 = digest('b');
    --fresh.nor_before.source_attempts;
    fresh.inventory_sha256 = digest('c');
    const auto current = observe(fresh, fresh.target_before_sha256);
    auto different = fresh;
    different.release_sha256 = digest('e');
    EXPECT_ANY_THROW(owner().prepare(different, current));
    ASSERT_EQ(owner().prepare(fresh, current), journal::Begin::published);
    const auto state = owner().latest();
    ASSERT_TRUE(state);
    EXPECT_EQ(state->intent, fresh);
    EXPECT_ANY_THROW(owner().prepare(original, observe(original, original.target_before_sha256)));
}

TEST_F(RaucInstallJournal, AbruptOwnerExitLeavesDurableIntentWithoutAnotherDispatch) {
    const auto intent = intent_for();
    const auto preimage = observe(intent, intent.target_before_sha256);
    lease.reset();
    const auto child = ::fork();
    ASSERT_GE(child, 0);
    if (child == 0) {
        try {
            const journal::Fd child_lease(::openat(directory.get(), "owner.lock", O_RDWR | O_CLOEXEC | O_NOFOLLOW));
            const journal::Journal child_owner(directory.get(), child_lease.get(), journal::DisarmPolicy::model_only, ::geteuid(), ::getegid(),
                [](journal::PublishStep step) { if (step == journal::PublishStep::directory_synced) { ::_exit(86); } });
            (void)child_owner.prepare(intent, preimage);
        } catch (...) { ::_exit(87); }
        ::_exit(88);
    }
    int status{};
    pid_t reaped{};
    do { reaped = ::waitpid(child, &status, 0); } while (reaped < 0 && errno == EINTR);
    ASSERT_EQ(reaped, child);
    ASSERT_TRUE(WIFEXITED(status));
    ASSERT_EQ(WEXITSTATUS(status), 86);

    open_lease();
    const auto state = owner().latest();
    ASSERT_TRUE(state);
    EXPECT_EQ(state->intent, intent);
    EXPECT_FALSE(state->receipt);
    EXPECT_EQ(owner().prepare(intent, preimage), journal::Begin::already_recorded);
    EXPECT_EQ(owner().complete(1, preimage, true, true).outcome, Readback::unchanged);
}

TEST_F(RaucInstallJournal, ReaderInventoryUsesTheSameHistoryAndFailsClosedWithoutOptIn) {
    const auto support=readers::parse_install(readers::install_support_text);
    const auto capture=[this] {
        return inventory::capture(directory.get(),lease.get(),{},::geteuid(),::getegid(),
                                  inventory::FormatSet::install_model);
    };
    const auto empty=capture();
    EXPECT_EQ(inventory::capture(directory.get(),lease.get(),{},::geteuid(),::getegid()).sha256,empty.sha256);
    EXPECT_FALSE(readers::permits_install_generation(support,support,empty.install));
    const auto intent=intent_for();
    ASSERT_EQ(owner().prepare(intent,observe(intent,intent.target_before_sha256)),journal::Begin::published);
    EXPECT_ANY_THROW(inventory::capture(directory.get(),lease.get(),{},::geteuid(),::getegid()));
    EXPECT_ANY_THROW(inventory::capture(directory.get(),lease.get(),{},::geteuid(),::getegid(),inventory::FormatSet::guarded_install));
    auto state=capture();
    ASSERT_TRUE(state.install);
    EXPECT_TRUE(state.install->pending);
    EXPECT_EQ(state.install->present[0],(readers::Range{1,1}));
    EXPECT_FALSE(state.install->present[1]);
    EXPECT_FALSE(readers::permits_install_generation(support,support,state.install));
    EXPECT_EQ(owner().complete(1,observe(intent,intent.candidate_sha256),true,false).outcome,Readback::installed);
    state=capture();
    ASSERT_TRUE(state.install);
    EXPECT_FALSE(state.install->pending);
    EXPECT_EQ(state.install->present[1],(readers::Range{1,1}));
    EXPECT_FALSE(readers::permits_install_generation(support,support,state.install));
    put("install-2-intent.next", "");
    state=capture();
    ASSERT_TRUE(state.install);
    EXPECT_TRUE(state.install->staging);
    EXPECT_FALSE(readers::permits_install_generation(support,support,state.install));
    put("install-3-intent.next", "");
    EXPECT_ANY_THROW(capture());
}

TEST_F(RaucInstallJournal, GuardedInventoryFencesIncompleteDisarmAndVerifiesAllFourFormats) {
    const auto support=readers::parse_install(readers::install_support_text);
    const auto capture=[this](inventory::FormatSet mode=inventory::FormatSet::guarded_install) {
        return inventory::capture(directory.get(),lease.get(),{},::geteuid(),::getegid(),mode);
    };
    const auto empty=capture();
    EXPECT_TRUE(readers::permits_install_generation(support,support,empty.install));

    const auto owner=guarded_owner();
    auto install_intent=intent_for(Slot::b);
    const auto disarm=make_disarm(install_intent);
    put("disarm-1-intent.next", "");
    const auto staged=capture();
    ASSERT_TRUE(staged.install);
    EXPECT_TRUE(staged.install->staging);
    EXPECT_EQ(staged.latest_generation,0U);
    EXPECT_FALSE(readers::permits_install_generation(support,support,staged.install));

    ASSERT_EQ(owner.prepare_disarm(disarm,disarm.before),journal::DisarmBegin::write_required);
    const auto pending=capture();
    ASSERT_TRUE(pending.install);
    EXPECT_TRUE(pending.install->pending);
    EXPECT_EQ(pending.latest_generation,1U);
    EXPECT_EQ(pending.install->present[2],(readers::Range{1,1}));
    EXPECT_FALSE(pending.install->present[3]);
    EXPECT_FALSE(readers::permits_install_generation(support,support,pending.install));
    EXPECT_ANY_THROW(capture(inventory::FormatSet::legacy));
    EXPECT_ANY_THROW(capture(inventory::FormatSet::install_model));

    (void)owner.complete_disarm(1,disarm.boot,disarm.source,disarm.after,true,false);
    EXPECT_TRUE(capture().install->pending);
    ASSERT_EQ(owner.prepare(install_intent,observe(install_intent,install_intent.target_before_sha256)),journal::Begin::published);
    EXPECT_TRUE(capture().install->pending);
    (void)owner.complete(1,observe(install_intent,install_intent.candidate_sha256),true,false);
    const auto completed=capture();
    ASSERT_TRUE(completed.install);
    EXPECT_NE(completed.sha256,pending.sha256);
    EXPECT_FALSE(readers::permits_install_generation(support,support,completed.install));
    for (std::size_t index=0;index<4;++index) { EXPECT_EQ(completed.install->present[index],(readers::Range{1,1})); }
    EXPECT_FALSE(completed.install->present[4]);
    EXPECT_FALSE(completed.install->present[5]);

    auto next=intent_for(); next.generation=2;
    const auto disarm_next=make_disarm(next);
    EXPECT_THROW(owner.prepare_disarm(disarm_next,disarm_next.before),std::runtime_error);
}

class RaucInstallJournalCut : public RaucInstallJournal, public ::testing::WithParamInterface<journal::PublishStep> {};

class RaucAtomicPublicationCut : public RaucInstallJournal, public ::testing::WithParamInterface<atomic_file::Step> {};

TEST_F(RaucInstallJournal, AtomicAdmissionOnlyExposesTheCompleteProtectedRecord) {
    const std::string name="health-admission-"+std::string(32,'e')+".json", bytes="{\"complete\":true,\"version\":1}\n";
    unsigned observations{};
    atomic_file::publish(directory.get(),name,bytes,::geteuid(),::getegid(),[&](auto step) {
        ++observations;
        const bool visible=step==atomic_file::Step::linked || step==atomic_file::Step::directory_synced;
        EXPECT_EQ(std::filesystem::exists(root/name),visible);
        std::size_t entries{}; for ([[maybe_unused]] const auto& item:std::filesystem::directory_iterator(root)) { ++entries; }
        EXPECT_EQ(entries,visible?2U:1U);
        if (visible) {
            std::ifstream input(root/name,std::ios::binary);
            EXPECT_EQ(std::string(std::istreambuf_iterator<char>(input),{}),bytes);
        }
    });
    EXPECT_EQ(observations,6U);
    struct stat info{}; ASSERT_EQ(::fstatat(directory.get(),name.c_str(),&info,AT_SYMLINK_NOFOLLOW),0);
    EXPECT_EQ(info.st_mode&07777,0600U); EXPECT_EQ(info.st_nlink,1U); EXPECT_EQ(info.st_uid,::geteuid());
    EXPECT_NO_THROW(atomic_file::synchronize(directory.get(),name,bytes,::geteuid(),::getegid()));
}

TEST_F(RaucInstallJournal, AtomicAdmissionNeverReplacesFilesOrFollowsAnExistingTarget) {
    const std::string bytes="{\"complete\":true}\n";
    put("existing.json","retained");
    EXPECT_THROW(atomic_file::publish(directory.get(),"existing.json",bytes,::geteuid(),::getegid()),std::runtime_error);
    ASSERT_EQ(::symlink("existing.json",(root/"alias.json").c_str()),0);
    EXPECT_THROW(atomic_file::publish(directory.get(),"alias.json",bytes,::geteuid(),::getegid()),std::runtime_error);
    ASSERT_EQ(::mkfifo((root/"pipe.json").c_str(),0600),0);
    EXPECT_THROW(atomic_file::publish(directory.get(),"pipe.json",bytes,::geteuid(),::getegid()),std::runtime_error);
    EXPECT_THROW(atomic_file::synchronize(directory.get(),"alias.json","retained",::geteuid(),::getegid()),std::runtime_error);
    EXPECT_THROW(atomic_file::synchronize(directory.get(),"pipe.json","retained",::geteuid(),::getegid()),std::runtime_error);
    std::ifstream input(root/"existing.json",std::ios::binary);
    EXPECT_EQ(std::string(std::istreambuf_iterator<char>(input),{}),"retained");
}

TEST_F(RaucInstallJournal, AtomicAdmissionRejectsBoundsAndUnsafeDirectoriesBeforePublishing) {
    const std::array<std::string,7> names{"", ".", "..", "../outside.json", "nested/file.json", "UPPER.json", std::string(129,'a')};
    for (const auto& name:names) {
        EXPECT_THROW(atomic_file::publish(directory.get(),name,"x",::geteuid(),::getegid()),std::runtime_error);
    }
    EXPECT_THROW(atomic_file::publish(directory.get(),"empty.json","",::geteuid(),::getegid()),std::runtime_error);
    EXPECT_THROW(atomic_file::publish(directory.get(),"oversize.json",std::string(atomic_file::max_bytes+1,'x'),::geteuid(),::getegid()),std::runtime_error);
    ASSERT_EQ(::fchmod(directory.get(),0777),0);
    EXPECT_THROW(atomic_file::publish(directory.get(),"unsafe.json","x",::geteuid(),::getegid()),std::runtime_error);
    ASSERT_EQ(::fchmod(directory.get(),0700),0);
    const auto name="max.json"; const std::string body(atomic_file::max_bytes,'x');
    EXPECT_NO_THROW(atomic_file::publish(directory.get(),name,body,::geteuid(),::getegid()));
    EXPECT_NO_THROW(atomic_file::synchronize(directory.get(),name,body,::geteuid(),::getegid()));
    EXPECT_THROW(atomic_file::synchronize(directory.get(),name,std::string(body.size(),'y'),::geteuid(),::getegid()),std::runtime_error);
    ASSERT_EQ(::chmod((root/name).c_str(),0644),0);
    EXPECT_THROW(atomic_file::synchronize(directory.get(),name,body,::geteuid(),::getegid()),std::runtime_error);
}

TEST_F(RaucInstallJournal, AtomicAdmissionDoesNotUseDirectWriteOnAnUnsupportedFilesystem) {
    const journal::Fd proc(::open("/proc/self/fd",O_RDONLY|O_DIRECTORY|O_CLOEXEC)); ASSERT_GE(proc.get(),0);
    EXPECT_THROW(atomic_file::publish(proc.get(),"admission-probe.json","x",::geteuid(),::getegid()),std::runtime_error);
}

TEST_P(RaucAtomicPublicationCut, ExceptionsLeaveOnlyAbsentOrCompleteAdmissionAndResumeDurability) {
    const std::string name="admission.json", bytes="{\"complete\":true,\"version\":1}\n";
    EXPECT_THROW(atomic_file::publish(directory.get(),name,bytes,::geteuid(),::getegid(),[&](auto step) {
        if (step==GetParam()) { throw std::runtime_error("cut"); }
    }),std::runtime_error);
    const bool linked=GetParam()==atomic_file::Step::linked || GetParam()==atomic_file::Step::directory_synced;
    EXPECT_EQ(std::filesystem::exists(root/name),linked);
    if (linked) { EXPECT_NO_THROW(atomic_file::synchronize(directory.get(),name,bytes,::geteuid(),::getegid())); }
    else { EXPECT_NO_THROW(atomic_file::publish(directory.get(),name,bytes,::geteuid(),::getegid())); }
    std::size_t count{}; for ([[maybe_unused]] const auto& item:std::filesystem::directory_iterator(root)) { ++count; }
    EXPECT_EQ(count,2U);
}

TEST_P(RaucAtomicPublicationCut, AbruptProcessExitCannotLeaveANamedPartialAdmission) {
    const std::string name="admission.json", bytes="{\"complete\":true,\"version\":1}\n";
    const auto child=::fork(); ASSERT_GE(child,0);
    if (child==0) {
        try {
            atomic_file::publish(directory.get(),name,bytes,::geteuid(),::getegid(),[&](auto step) { if(step==GetParam()){::_exit(86);} });
        } catch (...) { ::_exit(87); }
        ::_exit(88);
    }
    int status{}; pid_t result{}; do { result=::waitpid(child,&status,0); } while(result<0 && errno==EINTR);
    ASSERT_EQ(result,child); ASSERT_TRUE(WIFEXITED(status)); ASSERT_EQ(WEXITSTATUS(status),86);
    const bool linked=GetParam()==atomic_file::Step::linked || GetParam()==atomic_file::Step::directory_synced;
    EXPECT_EQ(std::filesystem::exists(root/name),linked);
    if (linked) { EXPECT_NO_THROW(atomic_file::synchronize(directory.get(),name,bytes,::geteuid(),::getegid())); }
    else { EXPECT_NO_THROW(atomic_file::publish(directory.get(),name,bytes,::geteuid(),::getegid())); }
}

INSTANTIATE_TEST_SUITE_P(AnonymousPublication,RaucAtomicPublicationCut,::testing::Values(
    atomic_file::Step::opened,atomic_file::Step::body_started,atomic_file::Step::written,
    atomic_file::Step::file_synced,atomic_file::Step::linked,atomic_file::Step::directory_synced));

TEST_F(RaucInstallJournal, NativeHealthIntentAndReceiptUseThePlanProtocolAndNeverRenewOldScope) {
    const ActivationFixture fixture;
    const HealthFixture health(fixture,Slot::b,2,5);
    publish_before_health(fixture,health,false);
    const auto intent=install::Json::parse(health.health_intent);
    EXPECT_EQ(health_plans().publish_intent(intent),journal::Begin::published);
    EXPECT_EQ(health_plans().publish_intent(intent),journal::Begin::already_recorded);
    EXPECT_EQ(health_plans().prepare_native(intent,nor::health_preimage_stamp(health.before_sector,{health.running}),health.nor,health.running),journal::Begin::published);
    EXPECT_EQ(health_plans().prepare_native(intent,nor::health_preimage_stamp(health.before_sector,{health.running}),health.nor,health.running),journal::Begin::already_recorded);
    EXPECT_THROW(health_plans().publish_receipt(install::Json::parse(health.health_receipt)),std::runtime_error);
    const auto receipt=install::Json::parse(health_plan::expected_receipt(health.health_intent));
    EXPECT_EQ(health_plans().publish_receipt(receipt),journal::Begin::published);
    auto state=slots::variables(health.sector); state["BOOT_B_LEFT"]="2";
    const auto actual=planned_observation(health,seal_state(state),"16000000-0000-0000-0000-000000000000");
    const auto done=health_plans().recover(health.operation,actual,true);
    EXPECT_EQ(done.at("phase"),"confirmed");
    const auto proof=guarded_owner().latest_good(); ASSERT_TRUE(proof);
    EXPECT_EQ(proof->value.boot,health.boot);
    EXPECT_NE(proof->value.nor.sector_sha256,actual.preimage.sector_sha256);
    const auto snapshot=inventory::capture(directory.get(),lease.get(),{},::geteuid(),::getegid(),inventory::FormatSet::guarded_install);
    EXPECT_FALSE(snapshot.install->pending);
    EXPECT_EQ(snapshot.facts[1].present,(readers::Range{5,5}));
    EXPECT_TRUE(snapshot.install->present[7]);
    auto old=readers::parse(readers::support_text); ASSERT_TRUE(old);
    old->values[1].read.maximum=4; old->values[1].write=readers::Range{2,4};
    EXPECT_EQ(readers::assess({readers::parse(readers::support_text),old,old},snapshot.facts).decision,readers::Decision::incompatible);
}

TEST_F(RaucInstallJournal, MissingPlanDoesNotProveThatAnOldV4IntentWasNeverGranted) {
    const ActivationFixture fixture;
    const HealthFixture health(fixture,Slot::b);
    publish_before_health(fixture,health);
    EXPECT_THROW(health_plans().recover(health.operation,planned_observation(health,health.before_sector,health.boot),true),std::runtime_error);
    EXPECT_FALSE(health_plans().outcome(health.operation));
}

TEST_F(RaucInstallJournal, ANoEffectPlanRemainsReadableAfterAnotherSlotConfirmsTheSameRevision) {
    const ActivationFixture fixture;
    const HealthFixture failed(fixture,Slot::b,2,5), fallback(fixture,Slot::a,3,5);
    publish_before_health(fixture,failed);
    ASSERT_EQ(health_plans().prepare(planned_health(failed)),journal::Begin::published);
    auto state=slots::variables(failed.before_sector); state["BOOT_A_LEFT"]="1";
    auto actual=planned_observation(failed,seal_state(state),fallback.boot); actual.running=Slot::a;
    EXPECT_EQ(health_plans().recover(failed.operation,actual,true).at("phase"),"unchanged_observed");
    (void)health_plans().publish_intent(install::Json::parse(fallback.health_intent));
    EXPECT_EQ(health_plans().prepare_native(install::Json::parse(fallback.health_intent),
        nor::health_preimage_stamp(fallback.before_sector,{Slot::a}),fallback.nor,Slot::a),journal::Begin::published);
    const auto confirmed=health_plans().recover(fallback.operation,planned_observation(fallback,fallback.sector,fallback.boot),true);
    EXPECT_EQ(confirmed.at("phase"),"confirmed");
    EXPECT_EQ(guarded_owner().latest_good()->value.running,Slot::a);
    EXPECT_EQ(health_plans().load(failed.operation),planned_health(failed));
    EXPECT_EQ(health_plans().recover(failed.operation,actual,true).at("phase"),"unchanged_observed");
    const auto snapshot=inventory::capture(directory.get(),lease.get(),{},::geteuid(),::getegid(),inventory::FormatSet::guarded_install);
    EXPECT_FALSE(snapshot.install->pending);
}

TEST_P(RaucInstallJournalCut, NativeIntentCutsCannotBecomeASecondGrantAfterReboot) {
    const ActivationFixture fixture;
    const HealthFixture health(fixture,Slot::b,2,5);
    publish_before_health(fixture,health,false);
    EXPECT_THROW(health_plans([this](auto step){if(step==GetParam()){throw std::runtime_error("cut");}})
        .publish_intent(install::Json::parse(health.health_intent)),std::runtime_error);
    const bool committed=std::filesystem::exists(root/("healthy-"+health.operation+"-intent.json"));
    (void)health_plans().discard_ungranted_intent_stages();
    EXPECT_FALSE(std::filesystem::exists(root/("healthy-"+health.operation+"-intent.next")));
    if (committed) {
        auto state=slots::variables(health.before_sector); state["BOOT_A_LEFT"]="1";
        auto actual=planned_observation(health,seal_state(state),"16000000-0000-0000-0000-000000000000"); actual.running=Slot::a;
        const auto done=health_plans().recover(health.operation,actual,true);
        EXPECT_EQ(done.at("phase"),"not_granted");
        EXPECT_EQ(done.at("record").at("observed_sha256"),actual.preimage.sector_sha256);
        EXPECT_NE(done.at("record").at("observed_sha256"),install::Json::parse(health.health_intent).at("before"));
    }
    EXPECT_FALSE(guarded_owner().latest_good());
}

TEST_P(RaucInstallJournalCut, NativePlanCutsResolveOnlyTheProvenNoEffectAcrossFallback) {
    const ActivationFixture fixture;
    const HealthFixture health(fixture,Slot::b,2,5);
    publish_before_health(fixture,health);
    EXPECT_THROW(health_plans([this](auto step){if(step==GetParam()){throw std::runtime_error("cut");}}).prepare(planned_health(health)),std::runtime_error);
    auto state=slots::variables(health.before_sector); state["BOOT_A_LEFT"]="1";
    auto actual=planned_observation(health,seal_state(state),"16000000-0000-0000-0000-000000000000"); actual.running=Slot::a;
    const auto done=health_plans().recover(health.operation,actual,true);
    EXPECT_EQ(done.at("phase"),(GetParam()==journal::PublishStep::renamed || GetParam()==journal::PublishStep::directory_synced)?"unchanged_observed":"not_granted");
    EXPECT_TRUE(install::record::same_no_effect(health.health_intent,done.at("record")));
    EXPECT_FALSE(guarded_owner().latest_good());
    (void)inventory::capture(directory.get(),lease.get(),{},::geteuid(),::getegid(),inventory::FormatSet::guarded_install);
}

TEST_P(RaucInstallJournalCut, NativeReceiptCutsRecoverExactOriginalProofAfterColdBoot) {
    const ActivationFixture fixture;
    const HealthFixture health(fixture,Slot::b,2,5);
    publish_before_health(fixture,health);
    ASSERT_EQ(health_plans().prepare(planned_health(health)),journal::Begin::published);
    const auto receipt=install::Json::parse(health_plan::expected_receipt(health.health_intent));
    EXPECT_THROW(health_plans([this](auto step){if(step==GetParam()){throw std::runtime_error("cut");}}).publish_receipt(receipt),std::runtime_error);
    (void)inventory::capture(directory.get(),lease.get(),{},::geteuid(),::getegid(),inventory::FormatSet::guarded_install);
    auto state=slots::variables(health.sector); state["BOOT_B_LEFT"]="2";
    const auto done=health_plans().recover(health.operation,planned_observation(health,seal_state(state),"16000000-0000-0000-0000-000000000000"),true);
    EXPECT_EQ(done.at("phase"),"confirmed");
    EXPECT_EQ(done.at("record"),receipt);
    ASSERT_TRUE(guarded_owner().latest_good());
    EXPECT_EQ(guarded_owner().latest_good()->value.boot,health.boot);
    EXPECT_FALSE(std::filesystem::exists(root/("healthy-"+health.operation+"-receipt.next")));
}

TEST_P(RaucInstallJournalCut, NativeLastGoodCutsRemainRecoverableAfterColdBoot) {
    const ActivationFixture fixture;
    const HealthFixture health(fixture,Slot::b,2,5);
    publish_before_health(fixture,health);
    ASSERT_EQ(health_plans().prepare(planned_health(health)),journal::Begin::published);
    (void)health_plans().publish_receipt(install::Json::parse(health_plan::expected_receipt(health.health_intent)));
    EXPECT_THROW(guarded_owner([this](auto step){if(step==GetParam()){throw std::runtime_error("cut");}})
        .record_good(1,health.boot,health.running,health.operation,health.nor),std::runtime_error);
    auto state=slots::variables(health.sector); state["BOOT_B_LEFT"]="2";
    const auto done=health_plans().recover(health.operation,planned_observation(health,seal_state(state),"16000000-0000-0000-0000-000000000000"),true);
    EXPECT_EQ(done.at("phase"),"confirmed");
    EXPECT_EQ(guarded_owner().latest_good()->value.revision,1U);
    EXPECT_FALSE(std::filesystem::exists(root/"last-good-1-1.next"));
}

TEST_F(RaucInstallJournal, HealthPlanIsDurableAndCannotItselfConfirmOrGrantAnotherInstall) {
    const ActivationFixture fixture;
    const HealthFixture health(fixture, Slot::b);
    const auto plan = planned_health(health);
    EXPECT_THROW(health_plans().prepare(plan), std::runtime_error);
    publish_health(fixture, health);
    ASSERT_TRUE(std::filesystem::remove(root / ("healthy-" + health.operation + "-receipt.json")));
    EXPECT_FALSE(health_plans().load(health.operation));
    EXPECT_EQ(health_plans().prepare(plan), journal::Begin::published);
    EXPECT_EQ(health_plans().prepare(plan), journal::Begin::already_recorded);
    EXPECT_EQ(health_plans().load(health.operation), plan);
    EXPECT_FALSE(guarded_owner().latest_good());
    auto next = intent_for(Slot::b); next.generation = 2;
    const auto disarm = make_disarm(next);
    EXPECT_THROW(guarded_owner().prepare_disarm(disarm, disarm.before), std::runtime_error);
    const auto snapshot=inventory::capture(directory.get(), lease.get(), {}, ::geteuid(), ::getegid(), inventory::FormatSet::guarded_install);
    EXPECT_TRUE(snapshot.install->present[7]);
    EXPECT_TRUE(snapshot.install->pending);
    put("healthy-" + health.operation + "-intent.json", health.health_intent + ' ');
    EXPECT_THROW(health_plans().load(health.operation), std::runtime_error);
}

TEST_F(RaucInstallJournal, HealthPlanRejectsForeignStagingAndUnsafePublishedFiles) {
    const ActivationFixture fixture;
    const HealthFixture health(fixture, Slot::b);
    const auto plan = planned_health(health);
    publish_health(fixture, health);
    put(plan_store::name(health.operation, true), "foreign");
    EXPECT_THROW(health_plans().prepare(plan), std::runtime_error);
    EXPECT_FALSE(std::filesystem::exists(root / plan_store::name(health.operation)));
    ASSERT_TRUE(std::filesystem::remove(root / plan_store::name(health.operation, true)));
    ASSERT_EQ(::mkfifo((root / plan_store::name(health.operation)).c_str(), 0600), 0);
    EXPECT_THROW(health_plans().load(health.operation), std::runtime_error);
    EXPECT_THROW(health_plans().prepare(plan), std::runtime_error);
}

TEST_F(RaucInstallJournal, HealthPlanCannotOvertakeOtherStagingOrUseAnUncommittedPredecessor) {
    const ActivationFixture fixture;
    const HealthFixture health(fixture, Slot::b);
    publish_health(fixture, health);
    const auto plan = planned_health(health);
    put("last-good-1-1.next", "");
    EXPECT_THROW(health_plans().prepare(plan), std::runtime_error);
    ASSERT_TRUE(std::filesystem::remove(root / "last-good-1-1.next"));
    const auto successor = health_plan::make(health.evidence(), health.running, plan.before, health.nor, 2, digest('a'));
    EXPECT_THROW(health_plans().prepare(successor), std::runtime_error);
    EXPECT_EQ(health_plans().prepare(plan), journal::Begin::published);
}

TEST_F(RaucInstallJournal, HealthPlanRejectsAStageBesideTheCommittedImmutablePlan) {
    const ActivationFixture fixture;
    const HealthFixture health(fixture, Slot::b);
    publish_health(fixture, health);
    const auto plan = planned_health(health);
    EXPECT_EQ(health_plans().prepare(plan), journal::Begin::published);
    put(plan_store::name(health.operation, true), "");
    EXPECT_THROW(health_plans().prepare(plan), std::runtime_error);
    EXPECT_THROW(health_plans().load(health.operation), std::runtime_error);
    ASSERT_TRUE(std::filesystem::remove(root / plan_store::name(health.operation, true)));
    EXPECT_EQ(health_plans().load(health.operation), plan);
}

TEST_F(RaucInstallJournal, HealthPlanCannotBeCreatedAfterTheSameHealthAlreadyCommitted) {
    const ActivationFixture fixture;
    const HealthFixture health(fixture, Slot::b);
    publish_health(fixture, health);
    const auto plan = planned_health(health);
    const auto proof = guarded_owner().record_good(1, health.boot, health.running, health.operation, health.nor);
    EXPECT_TRUE(health_plan::matches_completed(plan, proof.value));
    EXPECT_THROW(health_plans().prepare(plan), std::runtime_error);
    EXPECT_FALSE(health_plans().load(health.operation));
}

TEST_F(RaucInstallJournal, HealthPlanReservesBothTerminalEntriesBeforePublish) {
    const ActivationFixture fixture;
    const HealthFixture health(fixture, Slot::b);
    publish_health(fixture, health);
    const auto plan = planned_health(health);
    std::size_t entries = 0;
    for ([[maybe_unused]] const auto& entry : std::filesystem::directory_iterator(root)) { ++entries; }
    for (auto index = entries; index < journal::native_journal_entries - 2; ++index) { put("padding-" + std::to_string(index), "fixture"); }
    EXPECT_THROW(health_plans().prepare(plan), std::runtime_error);
    EXPECT_FALSE(std::filesystem::exists(root / plan_store::name(health.operation, true)));
    ASSERT_TRUE(std::filesystem::remove(root / ("padding-" + std::to_string(journal::native_journal_entries - 3))));
    EXPECT_EQ(health_plans().prepare(plan), journal::Begin::published);
}

TEST_P(RaucInstallJournalCut, HealthPlanPublishCutsRecoverWithoutReplacingCommittedIntent) {
    const ActivationFixture fixture;
    const HealthFixture health(fixture, Slot::b);
    publish_health(fixture, health);
    const auto plan = planned_health(health);
    EXPECT_THROW(health_plans([this](auto step) { if (step == GetParam()) { throw std::runtime_error("cut"); } })
        .prepare(plan), std::runtime_error);
    const auto existing = health_plans().load(health.operation);
    const auto next = health_plans().prepare(plan);
    EXPECT_EQ(next, existing ? journal::Begin::already_recorded : journal::Begin::published);
    EXPECT_EQ(health_plans().load(health.operation), plan);
    EXPECT_FALSE(std::filesystem::exists(root / plan_store::name(health.operation, true)));
    auto evidence = health.evidence(); evidence.health_receipt = {};
    auto state = slots::variables(health.sector); state["BOOT_B_LEFT"] = "2";
    EXPECT_TRUE(health_plan::resolve(plan, evidence,
        planned_observation(health, seal_state(state), "16000000-0000-0000-0000-000000000000"), true));
}

TEST_F(RaucInstallJournal, PreparedFallbackHealthAndInventoryUseTheSameObservationBinding) {
    FallbackFixture fixture;
    publish_planned_predecessor(fixture);
    const auto observation = fixture.observation(); ASSERT_TRUE(observation);
    (void)observations().publish(*observation);
    const auto intent = install::Json::parse(fixture.recovered.health_intent);
    EXPECT_EQ(fallback_plans().publish_intent(intent), journal::Begin::published);
    EXPECT_THROW(health_plans().prepare_native(intent, observation->before, fixture.recovered.nor, fixture.recovered.running), std::runtime_error);
    EXPECT_EQ(fallback_plans().prepare_native(intent, observation->before, fixture.recovered.nor, fixture.recovered.running), journal::Begin::published);
    const auto prepared = fallback_plans().load(fixture.recovered.operation); ASSERT_TRUE(prepared);
    EXPECT_EQ(prepared->expected.revision, 2U);
    EXPECT_EQ(prepared->expected.previous_sha256, install::record::sha(fixture.previous_good));
    EXPECT_EQ(prepared->before, observation->before);
    const auto inventory_view = [&] {
        return inventory::capture(directory.get(), lease.get(), {}, ::geteuid(), ::getegid(), inventory::FormatSet::fallback_install);
    };
    const auto pending = inventory_view(); ASSERT_TRUE(pending.install);
    EXPECT_TRUE(pending.install->present[8]);
    EXPECT_TRUE(pending.install->pending);
    EXPECT_TRUE(pending.install->present[7]);
    const auto support = readers::parse_install(readers::install_support_text);
    EXPECT_TRUE(readers::generation_readers_compatible(support, support, pending.install));
    auto legacy_note=install::Json::parse(readers::install_support_text);
    legacy_note["version"]=5; legacy_note["formats"].erase(8);
    EXPECT_FALSE(readers::generation_readers_compatible(readers::parse_install(legacy_note.dump()), support, pending.install));
    EXPECT_THROW(inventory::capture(directory.get(), lease.get(), {}, ::geteuid(), ::getegid(), inventory::FormatSet::guarded_install), std::runtime_error);
    const auto result = fallback_plans().recover(fixture.recovered.operation,
        planned_observation(fixture.recovered, fixture.recovered.sector, fixture.recovered.boot), true);
    EXPECT_EQ(result.at("phase"), "confirmed");
    const auto ready = inventory_view(); ASSERT_TRUE(ready.install);
    EXPECT_FALSE(ready.install->pending);
    const auto completed = fallback_owner().latest_good(); ASSERT_TRUE(completed);
    EXPECT_TRUE(health_plan::matches_completed(*prepared, completed->value));
    EXPECT_EQ(completed->value.running, fixture.recovered.running);
    EXPECT_EQ(completed->value.nor.target_attempts, 0U);
    EXPECT_EQ(journal::next_generation(fallback_owner().snapshot()), 2U);
    EXPECT_TRUE(readers::permits_install_generation(support, support, ready.install));
}

TEST_F(RaucInstallJournal, APreparedRoleChangeCannotBeWrittenBeforeItsObservation) {
    FallbackFixture fixture;
    publish_planned_predecessor(fixture);
    const auto intent = install::Json::parse(fixture.recovered.health_intent);
    (void)fallback_plans().publish_intent(intent);
    const auto before = nor::health_preimage_stamp(fixture.before, {fixture.recovered.running});
    EXPECT_THROW(fallback_plans().prepare_native(intent, before, fixture.recovered.nor, fixture.recovered.running), std::runtime_error);
    EXPECT_FALSE(std::filesystem::exists(root / plan_store::name(fixture.recovered.operation)));
    EXPECT_FALSE(std::filesystem::exists(root / plan_store::name(fixture.recovered.operation, true)));
    const auto observation = fixture.observation(); ASSERT_TRUE(observation);
    (void)observations().publish(*observation);
    auto wrong = before; wrong.stable_sha256 = digest('f');
    EXPECT_THROW(fallback_plans().prepare_native(intent, wrong, fixture.recovered.nor, fixture.recovered.running), std::runtime_error);
    EXPECT_EQ(fallback_plans().prepare_native(intent, before, fixture.recovered.nor, fixture.recovered.running), journal::Begin::published);
}

TEST_F(RaucInstallJournal, PendingSourceBootCannotGrantCandidateRenewalOrAnOlderSourceBoot) {
    FallbackFixture fixture(Slot::a, 1);
    publish_planned_predecessor(fixture);
    const auto observation = fixture.observation(); ASSERT_TRUE(observation);
    (void)observations().publish(*observation);
    HealthFixture older(fixture.installed, fixture.recovered.running, 4, 5);
    auto state = slots::variables(fixture.before); state["BOOT_A_LEFT"] = "0";
    rebase_health(older, state);
    const auto later = nor::observe_fallback(fixture.evidence(), older.before_sector, older.boot, older.running); ASSERT_TRUE(later);
    (void)observations().publish(*later);
    const auto intent = install::Json::parse(fixture.recovered.health_intent);
    (void)fallback_plans().publish_intent(intent);
    EXPECT_THROW(fallback_plans().prepare_native(intent, observation->before, fixture.recovered.nor, fixture.recovered.running), std::runtime_error);
    EXPECT_FALSE(std::filesystem::exists(root / plan_store::name(fixture.recovered.operation)));
    HealthFixture candidate(fixture.installed, fixture.confirmed.running, 5, 5);
    state = slots::variables(fixture.confirmed.sector); state["BOOT_B_LEFT"] = "2";
    rebase_health(candidate, state);
    const auto candidate_intent = install::Json::parse(candidate.health_intent);
    (void)fallback_plans().publish_intent(candidate_intent);
    EXPECT_THROW(fallback_plans().prepare_native(candidate_intent,
        nor::health_preimage_stamp(candidate.before_sector, {candidate.running}), candidate.nor, candidate.running), std::runtime_error);
    EXPECT_FALSE(std::filesystem::exists(root / plan_store::name(candidate.operation)));
}

TEST_F(RaucInstallJournal, InventoryRechecksTheObservationRatherThanOnlyThePlanSlot) {
    FallbackFixture fixture;
    publish_planned_predecessor(fixture);
    const auto observation = fixture.observation(); ASSERT_TRUE(observation);
    (void)observations().publish(*observation);
    const auto intent = install::Json::parse(fixture.recovered.health_intent);
    (void)fallback_plans().publish_intent(intent);
    (void)fallback_plans().prepare_native(intent, observation->before, fixture.recovered.nor, fixture.recovered.running);
    const auto leaf = fallback::name(1, fixture.recovered.boot);
    auto corrupt = *observation; corrupt.before.stable_sha256 = digest('f');
    put(leaf, fallback::encode(corrupt));
    // The previous proof remains bound; the plan's exact preimage is different.
    EXPECT_THROW(fallback_plans().load(fixture.recovered.operation), std::runtime_error);
    EXPECT_THROW(inventory::capture(directory.get(), lease.get(), {}, ::geteuid(), ::getegid(), inventory::FormatSet::fallback_install), std::runtime_error);
    put(leaf, fallback::encode(*observation));
    ASSERT_TRUE(fallback_plans().load(fixture.recovered.operation));
    auto plan = *fallback_plans().load(fixture.recovered.operation);
    plan.expected.previous_sha256 = digest('f');
    put(plan_store::name(fixture.recovered.operation), health_plan::encode(plan));
    EXPECT_THROW(inventory::capture(directory.get(), lease.get(), {}, ::geteuid(), ::getegid(), inventory::FormatSet::fallback_install), std::runtime_error);
}

TEST_F(RaucInstallJournal, HistoricalEffectIsResolvedBeforePublishingTheCurrentFallbackObservation) {
    FallbackFixture fixture;
    fixture.confirmed.health_receipt = health_plan::expected_receipt(fixture.confirmed.health_intent);
    fixture.previous_good = good::encode(good::make(fixture.confirmed.evidence(), fixture.confirmed.running, fixture.confirmed.nor, 1, ""));
    publish_health(fixture.installed, fixture.confirmed);
    ASSERT_TRUE(std::filesystem::remove(root / ("healthy-" + fixture.confirmed.operation + "-receipt.json")));
    const auto plan = planned_health(fixture.confirmed);
    (void)health_plans().prepare(plan);
    const auto observation = fixture.observation(); ASSERT_TRUE(observation);
    EXPECT_THROW(observations().publish(*observation), std::runtime_error);
    auto actual = planned_observation(fixture.confirmed, fixture.before, fixture.recovered.boot);
    actual.running = fixture.recovered.running;
    actual.historical_confirmed = nor::historical_health_stamp(plan, fixture.before, actual.boot, actual.running);
    const auto result = health_plans().recover(fixture.confirmed.operation, actual, true);
    EXPECT_EQ(result.at("phase"), "historical_confirmed");
    EXPECT_EQ(guarded_owner().latest_good()->bytes, fixture.previous_good);
    EXPECT_EQ(result.at("record").at("boot"), fixture.confirmed.boot);
    EXPECT_EQ(result.at("record").at("after"), fixture.confirmed.nor.sector_sha256);
    EXPECT_EQ(observations().publish(*observation), journal::Begin::published);
    EXPECT_TRUE(fallback_owner().snapshot().fallback_pending);
    EXPECT_FALSE(std::filesystem::exists(root / ("healthy-" + fixture.recovered.operation + "-intent.json")));
}

TEST_P(RaucInstallJournalCut, FallbackHealthPlanCutsKeepTheOriginalObservationAndPredecessor) {
    FallbackFixture fixture;
    publish_planned_predecessor(fixture);
    const auto observation = fixture.observation(); ASSERT_TRUE(observation);
    (void)observations().publish(*observation);
    const auto intent = install::Json::parse(fixture.recovered.health_intent);
    (void)fallback_plans().publish_intent(intent);
    EXPECT_THROW(fallback_plans([this](auto step) { if (step == GetParam()) { throw std::runtime_error("cut"); } })
        .prepare_native(intent, observation->before, fixture.recovered.nor, fixture.recovered.running), std::runtime_error);
    const auto snapshot = inventory::capture(directory.get(), lease.get(), {}, ::geteuid(), ::getegid(), inventory::FormatSet::fallback_install);
    ASSERT_TRUE(snapshot.install);
    EXPECT_TRUE(snapshot.install->pending);
    const auto existing = fallback_plans().load(fixture.recovered.operation);
    EXPECT_EQ(fallback_plans().prepare_native(intent, observation->before, fixture.recovered.nor, fixture.recovered.running),
        existing ? journal::Begin::already_recorded : journal::Begin::published);
    EXPECT_FALSE(std::filesystem::exists(root / plan_store::name(fixture.recovered.operation, true)));
    EXPECT_EQ(observations().lookup(1, fixture.recovered.boot), observation);
    EXPECT_EQ(fallback_owner().latest_good()->bytes, fixture.previous_good);
    EXPECT_FALSE(fallback_plans().receipt(fixture.recovered.operation));
}

TEST_P(RaucInstallJournalCut, FallbackHealthReceiptCutsRecoverOnlyThePreparedSourceHealth) {
    FallbackFixture fixture;
    publish_planned_predecessor(fixture);
    const auto observation = fixture.observation(); ASSERT_TRUE(observation);
    (void)observations().publish(*observation);
    const auto intent = install::Json::parse(fixture.recovered.health_intent);
    (void)fallback_plans().publish_intent(intent);
    (void)fallback_plans().prepare_native(intent, observation->before, fixture.recovered.nor, fixture.recovered.running);
    const auto actual = planned_observation(fixture.recovered, fixture.recovered.sector, fixture.recovered.boot);
    EXPECT_THROW(fallback_plans([this](auto step) { if (step == GetParam()) { throw std::runtime_error("cut"); } })
        .recover(fixture.recovered.operation, actual, true), std::runtime_error);
    const auto snapshot = inventory::capture(directory.get(), lease.get(), {}, ::geteuid(), ::getegid(), inventory::FormatSet::fallback_install);
    ASSERT_TRUE(snapshot.install);
    EXPECT_TRUE(snapshot.install->pending);
    const auto result = fallback_plans().recover(fixture.recovered.operation, actual, true);
    EXPECT_EQ(result.at("phase"), "confirmed");
    EXPECT_EQ(result.at("record").at("boot"), fixture.recovered.boot);
    const auto proof = fallback_owner().latest_good(); ASSERT_TRUE(proof);
    EXPECT_EQ(proof->value.running, fixture.recovered.running);
    EXPECT_EQ(proof->value.previous_sha256, install::record::sha(fixture.previous_good));
    EXPECT_EQ(proof->value.nor.target_attempts, 0U);
    EXPECT_FALSE(fallback_owner().snapshot().fallback_pending);
}

TEST_P(RaucInstallJournalCut, HistoricalProofCutsRecoverAfterActualFallbackWithoutRegrant) {
    FallbackFixture fixture;
    fixture.confirmed.health_receipt = health_plan::expected_receipt(fixture.confirmed.health_intent);
    publish_health(fixture.installed, fixture.confirmed);
    const auto plan = planned_health(fixture.confirmed);
    (void)health_plans().prepare(plan);
    EXPECT_THROW(guarded_owner([this](auto step) { if (step == GetParam()) { throw std::runtime_error("cut"); } })
        .record_good(1, fixture.confirmed.boot, fixture.confirmed.running, fixture.confirmed.operation, fixture.confirmed.nor), std::runtime_error);
    auto actual = planned_observation(fixture.confirmed, fixture.before, fixture.recovered.boot);
    actual.running = fixture.recovered.running;
    actual.historical_confirmed = nor::historical_health_stamp(plan, fixture.before, actual.boot, actual.running);
    const auto result = health_plans().recover(fixture.confirmed.operation, actual, true);
    EXPECT_EQ(result.at("phase"), "historical_confirmed");
    const auto proof = guarded_owner().latest_good(); ASSERT_TRUE(proof);
    EXPECT_EQ(proof->value.boot, fixture.confirmed.boot);
    EXPECT_EQ(proof->value.running, fixture.confirmed.running);
    EXPECT_FALSE(std::filesystem::exists(root / "last-good-1-1.next"));
}

TEST_F(RaucInstallJournal, GenerationFallbackBindingSurvivesPublicationEffectProofAndSameBootRestart) {
    for (const auto source : {Slot::a, Slot::b}) {
        FallbackFixture fixture(source);
        // The two directions have independent protected histories.
        if (source == Slot::b) {
            for (const auto& path : std::filesystem::directory_iterator(root)) {
                if (path.path().filename() != "owner.lock") { ASSERT_TRUE(std::filesystem::remove(path.path())); }
            }
        }
        publish_planned_predecessor(fixture);
        const auto capture = [&](std::string_view sector) {
            return generation_source::capture_sector(directory.get(),lease.get(),fixture.recovered.boot,source,sector,::geteuid(),::getegid());
        };
        const auto before=capture(fixture.before); ASSERT_TRUE(before.fallback_observation);
        EXPECT_FALSE(before.recovery_only);
        const auto bound=before.binding();
        EXPECT_EQ(bound.at("fallback_observation_sha256"),install::record::sha(fallback::encode(*before.fallback_observation)));
        EXPECT_FALSE(std::filesystem::exists(root/fallback::name(1,fixture.recovered.boot)));
        (void)observations().publish(*before.fallback_observation);
        EXPECT_EQ(capture(fixture.before).binding(),bound);
        const auto intent=install::Json::parse(fixture.recovered.health_intent);
        (void)fallback_plans().publish_intent(intent);
        (void)fallback_plans().prepare_native(intent,before.fallback_observation->before,fixture.recovered.nor,source);
        // Effect happened, no receipt or last-good yet. The immutable binding
        // must not depend on whether a later publication has already happened.
        EXPECT_EQ(capture(fixture.recovered.sector).binding(),bound);
        (void)fallback_plans().recover(fixture.recovered.operation,
            planned_observation(fixture.recovered,fixture.recovered.sector,fixture.recovered.boot),true);
        EXPECT_EQ(capture(fixture.recovered.sector).binding(),bound);
        ASSERT_TRUE(fallback_owner().latest_good());
        EXPECT_EQ(fallback_owner().latest_good()->value.running,source);
    }
}

TEST_F(RaucInstallJournal, GenerationCannotAcceptAChangedFallbackPreimageOrAnEffectWithoutItsPlan) {
    FallbackFixture fixture;
    publish_planned_predecessor(fixture);
    const auto observation=fixture.observation(); ASSERT_TRUE(observation);
    (void)observations().publish(*observation);
    const auto capture = [&](std::string_view sector) {
        return generation_source::capture_sector(directory.get(),lease.get(),fixture.recovered.boot,fixture.recovered.running,sector,::geteuid(),::getegid());
    };
    auto changed=slots::variables(fixture.before); changed["UNRELATED"]="changed";
    EXPECT_THROW(capture(seal_state(changed)),std::runtime_error);
    (void)fallback_plans().publish_intent(install::Json::parse(fixture.recovered.health_intent));
    EXPECT_THROW(capture(fixture.recovered.sector),std::runtime_error);
    (void)fallback_plans().prepare_native(install::Json::parse(fixture.recovered.health_intent),observation->before,fixture.recovered.nor,fixture.recovered.running);
    ASSERT_TRUE(capture(fixture.recovered.sector).fallback_observation);
    ASSERT_TRUE(std::filesystem::remove(root/fallback::name(1,fixture.recovered.boot)));
    EXPECT_THROW(capture(fixture.recovered.sector),std::runtime_error);
}

TEST_F(RaucInstallJournal, GenerationHistoricalRecoveryOnlyViewCannotCreateAdmissionBeforeProof) {
    FallbackFixture fixture;
    fixture.confirmed.health_receipt=health_plan::expected_receipt(fixture.confirmed.health_intent);
    publish_health(fixture.installed,fixture.confirmed);
    ASSERT_TRUE(std::filesystem::remove(root/("healthy-"+fixture.confirmed.operation+"-receipt.json")));
    const auto plan=planned_health(fixture.confirmed); (void)health_plans().prepare(plan);
    const auto capture = [&] {
        return generation_source::capture_sector(directory.get(),lease.get(),fixture.recovered.boot,fixture.recovered.running,fixture.before,::geteuid(),::getegid());
    };
    const auto provisional=capture();
    EXPECT_TRUE(provisional.recovery_only);
    EXPECT_FALSE(provisional.fallback_observation);
    EXPECT_THROW(provisional.binding(),std::runtime_error);
    auto actual=planned_observation(fixture.confirmed,fixture.before,fixture.recovered.boot);
    actual.running=fixture.recovered.running;
    actual.historical_confirmed=nor::historical_health_stamp(plan,fixture.before,actual.boot,actual.running);
    EXPECT_EQ(health_plans().recover(fixture.confirmed.operation,actual,true).at("phase"),"historical_confirmed");
    const auto ready=capture();
    EXPECT_FALSE(ready.recovery_only);
    ASSERT_TRUE(ready.fallback_observation);
    EXPECT_NO_THROW(ready.binding());
    EXPECT_EQ(ready.images(),provisional.images());
}

TEST_F(RaucInstallJournal, GenerationColdSourceBootUsesTheRecoveredProofWithoutReusingAnotherBootObservation) {
    FallbackFixture fixture;
    publish_planned_predecessor(fixture);
    const auto observation=fixture.observation(); ASSERT_TRUE(observation); (void)observations().publish(*observation);
    const auto intent=install::Json::parse(fixture.recovered.health_intent); (void)fallback_plans().publish_intent(intent);
    (void)fallback_plans().prepare_native(intent,observation->before,fixture.recovered.nor,fixture.recovered.running);
    (void)fallback_plans().recover(fixture.recovered.operation,
        planned_observation(fixture.recovered,fixture.recovered.sector,fixture.recovered.boot),true);
    auto cold=slots::variables(fixture.recovered.sector); cold["BOOT_A_LEFT"]="2";
    const auto view=generation_source::capture_sector(directory.get(),lease.get(),"04000000-0000-0000-0000-000000000000",
        fixture.recovered.running,seal_state(cold),::geteuid(),::getegid());
    EXPECT_FALSE(view.fallback_observation);
    EXPECT_FALSE(view.recovery_only);
    EXPECT_FALSE(view.binding().contains("fallback_observation_sha256"));
    EXPECT_EQ(view.images(),generation_view(fixture.installed).images());
}

TEST_F(RaucInstallJournal, GenerationNextSourceBootResolvesTheOldUngrantablePlanBeforeNewObservationPublication) {
    FallbackFixture fixture;
    publish_planned_predecessor(fixture);
    const auto first=fixture.observation(); ASSERT_TRUE(first); (void)observations().publish(*first);
    const auto intent=install::Json::parse(fixture.recovered.health_intent); (void)fallback_plans().publish_intent(intent);
    (void)fallback_plans().prepare_native(intent,first->before,fixture.recovered.nor,fixture.recovered.running);
    auto next=slots::variables(fixture.before); next["BOOT_A_LEFT"]="0";
    const auto sector=seal_state(next); const auto boot="04000000-0000-0000-0000-000000000000";
    const auto view=generation_source::capture_sector(directory.get(),lease.get(),boot,fixture.recovered.running,sector,::geteuid(),::getegid());
    ASSERT_TRUE(view.fallback_observation);
    EXPECT_EQ(view.fallback_observation->before.source_attempts,0U);
    auto actual=planned_observation(fixture.recovered,sector,boot);
    EXPECT_EQ(fallback_plans().recover(fixture.recovered.operation,actual,true).at("phase"),"unchanged_observed");
    EXPECT_EQ(observations().publish(*view.fallback_observation),journal::Begin::published);
    EXPECT_EQ(fallback_owner().snapshot().fallback_attempts,0U);
}

class RaucPreconfirmFallback : public RaucInstallJournal, public ::testing::WithParamInterface<Slot> {};

TEST_P(RaucPreconfirmFallback, SourcePromotionProducesTheStrictHealthyImageWithoutReenablingTheCandidate) {
    const ActivationFixture fixture(GetParam());
    const HealthFixture health(fixture,GetParam(),2,5);
    publish_before_health(fixture,health,false);
    const slots::SlotRoles roles{GetParam()};
    const auto entries=guarded_owner().snapshot().entries;
    for (const auto remaining : {"1","0"}) {
        auto state=slots::variables(health.before_sector); state[roles.source().counter]=remaining;
        const auto sector=seal_state(state);
        const auto view=generation_source::capture_sector(directory.get(),lease.get(),health.boot,GetParam(),sector,::geteuid(),::getegid());
        EXPECT_TRUE(view.promotes_source()); EXPECT_FALSE(view.fallback_observation);
        EXPECT_FALSE(view.recovery_only);
        EXPECT_EQ(view.binding(),generation_view(fixture).binding());
        const auto after=sbk::edge::rauc_confirmation_lab::healthy_boot_state(state,roles.source().name,
            sbk::edge::rauc_confirmation_lab::HealthBootOrder::promote_exhausted_fallback);
        EXPECT_EQ(after.at(roles.target().counter),"0");
        EXPECT_EQ(after.at(roles.source().counter),"3");
        EXPECT_NO_THROW(nor::stamp(seal_state(after),roles));
        EXPECT_EQ(guarded_owner().snapshot().entries,entries); // Capture publishes no proof/observation.
    }
}

TEST_P(RaucPreconfirmFallback, ATrialCandidateDoesNotSelectSourcePromotion) {
    const ActivationFixture fixture(GetParam());
    const auto candidate=fixture.installed.target;
    const HealthFixture health(fixture,candidate,2,5);
    publish_before_health(fixture,health,false);
    const auto view=generation_source::capture_sector(directory.get(),lease.get(),health.boot,candidate,
        health.before_sector,::geteuid(),::getegid());
    EXPECT_FALSE(view.promotes_source()); EXPECT_FALSE(view.fallback_observation);
    EXPECT_NO_THROW(nor::stamp(health.sector,{candidate}));
}

TEST_P(RaucPreconfirmFallback, WrongCountersBootMarkersOrderAndTailCannotAuthorizePromotion) {
    const ActivationFixture fixture(GetParam());
    const HealthFixture health(fixture,GetParam(),2,5);
    publish_before_health(fixture,health,false);
    const slots::SlotRoles roles{GetParam()};
    const auto capture=[&](std::string_view sector,std::string_view boot=std::string_view{}) {
        return generation_source::capture_sector(directory.get(),lease.get(),boot.empty()?health.boot:boot,
            GetParam(),sector,::geteuid(),::getegid());
    };
    for (unsigned mode=0;mode<5;++mode) {
        auto changed=slots::variables(health.before_sector);
        if (mode==0) { changed[roles.target().counter]="1"; }
        if (mode==1) { changed[roles.source().counter]="2"; }
        if (mode==2) { changed["SBK_TRIAL_OP"]=std::string(32,'e'); }
        if (mode==3) { changed["BOOT_ORDER"]=std::string(roles.source().name)+' '+roles.target().name; }
        if (mode==4) { changed["unrelated"]="changed"; }
        EXPECT_THROW(capture(seal_state(changed)),std::runtime_error) << mode;
    }
    EXPECT_THROW(capture(health.before_sector,fixture.installed.boot),std::runtime_error);
    auto tail=health.before_sector; tail.back()^=1;
    EXPECT_THROW(capture(tail),std::runtime_error);
}

TEST_P(RaucPreconfirmFallback, PreparedAndCommittedSourceHealthKeepsTheSameBindingWithoutANewGrant) {
    const ActivationFixture fixture(GetParam());
    const HealthFixture health(fixture,GetParam(),2,5);
    publish_before_health(fixture,health,false);
    const auto capture=[&](std::string_view sector) {
        return generation_source::capture_sector(directory.get(),lease.get(),health.boot,GetParam(),sector,::geteuid(),::getegid());
    };
    const auto original=capture(health.before_sector); ASSERT_TRUE(original.promotes_source());
    const auto intent=install::Json::parse(health.health_intent);
    ASSERT_EQ(health_plans().publish_intent(intent),journal::Begin::published);
    ASSERT_EQ(health_plans().prepare_native(intent,nor::health_preimage_stamp(health.before_sector,{GetParam()}),health.nor,GetParam()),
        journal::Begin::published);
    EXPECT_EQ(capture(health.before_sector).binding(),original.binding());
    const auto after=capture(health.sector);
    EXPECT_FALSE(after.promotes_source()); EXPECT_EQ(after.binding(),original.binding());
    const auto result=health_plans().recover(health.operation,planned_observation(health,health.sector,health.boot),true);
    EXPECT_EQ(result.at("phase"),"confirmed");
    const auto good=guarded_owner().latest_good(); ASSERT_TRUE(good);
    EXPECT_EQ(good->value.running,GetParam()); EXPECT_EQ(good->value.boot,health.boot);
    EXPECT_FALSE(capture(health.sector).promotes_source());
}

INSTANTIATE_TEST_SUITE_P(BothSlots,RaucPreconfirmFallback,::testing::Values(Slot::a,Slot::b));

TEST_F(RaucInstallJournal, SnapshotOwnsItsValuesAndARefreshSeesThePublishedHealthProof) {
    const ActivationFixture fixture;
    const HealthFixture health(fixture, Slot::b);
    publish_health(fixture, health);
    auto previous = guarded_owner().snapshot();
    ASSERT_TRUE(previous.latest && previous.latest_disarm && previous.latest_activation);
    EXPECT_FALSE(previous.latest_good);
    const auto original_job = previous.latest->intent.job;
    const auto recorded = guarded_owner().record_good(1, health.boot, health.running, health.operation, health.nor);
    const auto current = guarded_owner().snapshot();
    ASSERT_TRUE(current.latest_good);
    EXPECT_EQ(current.latest_good->bytes, recorded.bytes);
    EXPECT_GT(current.entries, previous.entries);
    EXPECT_FALSE(previous.latest_good);
    previous.latest->intent.job = std::string(32, 'f');
    ASSERT_TRUE(current.latest && guarded_owner().snapshot().latest);
    EXPECT_EQ(current.latest->intent.job, original_job);
    EXPECT_EQ(guarded_owner().snapshot().latest->intent.job, original_job);
}

TEST_F(RaucInstallJournal, SnapshotRevalidatesHistoricalBindingsInsteadOfReusingAnOlderView) {
    const ActivationFixture fixture;
    const HealthFixture health(fixture, Slot::b);
    publish_health(fixture, health);
    const auto recorded = guarded_owner().record_good(1, health.boot, health.running, health.operation, health.nor);
    const auto previous = guarded_owner().snapshot();
    ASSERT_TRUE(previous.latest_good);
    auto corrupt = install::Json::parse(recorded.bytes);
    corrupt["health_receipt_sha256"] = digest('f');
    put("last-good-1-1.json", corrupt.dump());
    EXPECT_THROW(guarded_owner().snapshot(), std::runtime_error);
    EXPECT_EQ(previous.latest_good->bytes, recorded.bytes);
    put("last-good-1-1.json", recorded.bytes);
    EXPECT_EQ(guarded_owner().snapshot().latest_good->bytes, recorded.bytes);
}

TEST_F(RaucInstallJournal, APreviouslyValidatedHealthRecordCannotHideChangedFileBytes) {
    const ActivationFixture fixture;
    const HealthFixture health(fixture, Slot::b);
    publish_health(fixture, health);
    (void)guarded_owner().record_good(1, health.boot, health.running, health.operation, health.nor);
    ASSERT_TRUE(guarded_owner().snapshot().latest_good);
    auto changed = install::Json::parse(health.health_receipt);
    changed["effect_dispatches"] = 0;
    put("healthy-" + health.operation + "-receipt.json", changed.dump());
    EXPECT_THROW(guarded_owner().snapshot(), std::runtime_error);
    put("healthy-" + health.operation + "-receipt.json", health.health_receipt);
    EXPECT_TRUE(guarded_owner().snapshot().latest_good);
}

TEST_F(RaucInstallJournal, LastGoodEnablesTheNextOppositeSlotInstallAfterColdBoot) {
    const ActivationFixture fixture;
    const HealthFixture health(fixture, Slot::b);
    publish_health(fixture, health);
    const auto owner = guarded_owner();
    const auto recorded = owner.record_good(1, health.boot, health.running, health.operation, health.nor);
    EXPECT_EQ(recorded.value.revision, 1U);
    EXPECT_EQ(owner.record_good(1, health.boot, health.running, health.operation, health.nor).bytes, recorded.bytes);
    const auto ready = inventory::capture(directory.get(), lease.get(), {}, ::geteuid(), ::getegid(), inventory::FormatSet::guarded_install);
    const auto support = readers::parse_install(readers::install_support_text);
    EXPECT_TRUE(readers::permits_install_generation(support, support, ready.install));
    auto state = slots::variables(health.sector);
    state["BOOT_B_LEFT"] = "2";
    const auto before = nor::stamp(seal_state(state), {Slot::b});
    auto next = intent_for(Slot::b);
    next.generation = 2;
    next.boot = "16000000-0000-0000-0000-000000000000";
    next.source_sha256 = recorded.value.source_sha256;
    next.target_before_sha256 = recorded.value.other_sha256;
    next.candidate_sha256 = digest('e');
    state["BOOT_A_LEFT"] = "0";
    next.nor_before = nor::stamp(seal_state(state), {Slot::b});
    auto disarm = disarm::bind(next, std::string(32,'c'), digest('f'), before);
    EXPECT_THROW(owner.prepare_disarm(disarm, before), std::runtime_error);
    disarm.source_confirmation_sha256 = install::record::sha(recorded.bytes);
    ASSERT_EQ(owner.prepare_disarm(disarm, before), journal::DisarmBegin::write_required);
    (void)owner.complete_disarm(2, next.boot, Slot::b, next.nor_before, true, false);
    auto wrong = next;
    wrong.target_before_sha256 = digest('f');
    EXPECT_THROW(owner.prepare(wrong, observe(wrong, wrong.target_before_sha256)), std::runtime_error);
    ASSERT_EQ(owner.prepare(next, observe(next, next.target_before_sha256)), journal::Begin::published);
    EXPECT_EQ(owner.complete(2, observe(next, next.candidate_sha256), true, false).outcome, Readback::installed);
    const auto pending = inventory::capture(directory.get(), lease.get(), {}, ::geteuid(), ::getegid(), inventory::FormatSet::guarded_install);
    EXPECT_EQ(pending.latest_generation, 2U);
    EXPECT_TRUE(pending.install->present[6]);
    EXPECT_TRUE(pending.install->pending);
    EXPECT_FALSE(readers::permits_install_generation(support, support, pending.install));
    const auto installed=owner.latest();ASSERT_TRUE(installed&&installed->receipt);
    const auto operation=std::string(32,'d');
    const auto after=nor::activation_stamp(seal_state(activation_guard::expected_state(next,operation,state)),{Slot::b});
    const auto activation2=activation::bind(installed->bytes,install::encode_receipt(*installed->receipt),operation,after,2);
    ASSERT_EQ(owner.prepare_activation(activation2,next.nor_before),journal::Begin::published);
    const auto mixed=inventory::capture(directory.get(),lease.get(),{},::geteuid(),::getegid(),inventory::FormatSet::guarded_install);
    ASSERT_TRUE(mixed.install);EXPECT_EQ(mixed.install->present[4],(readers::Range{1,2}));
    EXPECT_EQ(owner.snapshot().activation_min_version,1U);EXPECT_EQ(owner.snapshot().activation_max_version,2U);
}

TEST_F(RaucInstallJournal, LastGoodRevisionsAppendAfterNewBootAndKeepEveryHealthBinding) {
    const ActivationFixture fixture;
    const HealthFixture first(fixture, Slot::b), second(fixture, Slot::b, 3);
    publish_health(fixture, first);
    const auto a = guarded_owner().record_good(1, first.boot, first.running, first.operation, first.nor);
    put("healthy-" + second.operation + "-intent.json", second.health_intent);
    put("healthy-" + second.operation + "-receipt.json", second.health_receipt);
    const auto b = guarded_owner().record_good(1, second.boot, second.running, second.operation, second.nor);
    EXPECT_EQ(b.value.revision, 2U);
    EXPECT_EQ(b.value.previous_sha256, install::record::sha(a.bytes));
    EXPECT_EQ(guarded_owner().latest_good()->bytes, b.bytes);
    auto old = install::Json::parse(a.bytes);
    old["health_receipt_sha256"] = digest('f');
    put("last-good-1-1.json", old.dump());
    EXPECT_THROW(guarded_owner().latest_good(), std::runtime_error);
}

TEST_P(RaucInstallJournalCut, LastGoodPublishCutsRecoverWithoutReplacingCommittedProof) {
    const ActivationFixture fixture;
    const HealthFixture health(fixture, Slot::b);
    publish_health(fixture, health);
    EXPECT_THROW(guarded_owner([this](auto step) { if (step == GetParam()) { throw std::runtime_error("cut"); } })
        .record_good(1, health.boot, health.running, health.operation, health.nor), std::runtime_error);
    const auto current = guarded_owner().latest_good();
    const auto proof = guarded_owner().record_good(1, health.boot, health.running, health.operation, health.nor);
    EXPECT_EQ(proof.value.revision, 1U);
    EXPECT_FALSE(std::filesystem::exists(root / "last-good-1-1.next"));
    if (current) { EXPECT_EQ(current->bytes, proof.bytes); }
}

TEST_F(RaucInstallJournal, ActivationNeedsInstalledReceiptAndCanOnlyPublishOnce) {
    const ActivationFixture fixture(Slot::b);
    EXPECT_THROW(guarded_owner().prepare_activation(fixture.intent, fixture.intent.before), std::runtime_error);
    publish_installed(fixture);
    const auto owner = guarded_owner();
    auto wrong = fixture.intent;
    wrong.install_receipt_sha256 = digest('f');
    EXPECT_THROW(owner.prepare_activation(wrong, wrong.before), std::runtime_error);
    EXPECT_THROW(owner.prepare_activation(fixture.intent, fixture.intent.after), std::runtime_error);
    ASSERT_EQ(owner.prepare_activation(fixture.intent, fixture.intent.before), journal::Begin::published);
    EXPECT_EQ(guarded_owner().prepare_activation(fixture.intent, fixture.intent.before), journal::Begin::already_recorded);
    EXPECT_THROW(this->owner().latest(), std::runtime_error); // The model reader rejects the new filename.
    const auto receipt = owner.complete_activation(1, fixture.intent.boot, fixture.installed.source, fixture.intent.after, true, false);
    EXPECT_EQ(receipt.outcome, activation::Readback::activated);
    EXPECT_EQ(guarded_owner().latest_activation()->receipt, receipt);
    auto next = intent_for(); next.generation = 2;
    const auto disarm = make_disarm(next);
    EXPECT_THROW(owner.prepare_disarm(disarm, disarm.before), std::runtime_error);
    const auto captured = inventory::capture(directory.get(), lease.get(), {}, ::geteuid(), ::getegid(), inventory::FormatSet::guarded_install);
    ASSERT_TRUE(captured.install);
    EXPECT_TRUE(captured.install->pending);
    EXPECT_EQ(captured.install->present[4], (readers::Range{1,1}));
    EXPECT_EQ(captured.install->present[5], (readers::Range{1,1}));
}
TEST(RaucActivationRecord, DispatchProtocol2IsExplicitAndV1BytesStayCanonical) {
    const ActivationFixture fixture;const auto legacy=activation::encode(fixture.intent);
    EXPECT_EQ(activation::decode_intent(legacy),fixture.intent);EXPECT_FALSE(install::Json::parse(legacy).contains("dispatch_protocol"));
    auto next=fixture.intent;next.version=2;const auto bytes=activation::encode(next);ASSERT_EQ(activation::decode_intent(bytes),next);
    EXPECT_TRUE(activation::bound(next,install::encode_intent(fixture.installed),install::encode_receipt(fixture.installed_receipt)));
    const auto witness=activation::dispatch_pending(bytes);EXPECT_TRUE(activation::matches_dispatch(bytes,witness));
    EXPECT_FALSE(activation::decode_receipt(witness));EXPECT_FALSE(activation::matches_dispatch(legacy,witness));
    auto bad=install::Json::parse(bytes);bad["dispatch_protocol"]="unknown";EXPECT_FALSE(activation::decode_intent(bad.dump()));
    bad=install::Json::parse(bytes);bad["version"]=1;EXPECT_FALSE(activation::decode_intent(bad.dump()));
    EXPECT_THROW(activation::dispatch_pending(legacy),std::runtime_error);
}
TEST_F(RaucInstallJournal, Version2IntentWithoutWitnessCanRetryOnlyInOriginalBootAndPreimage) {
    namespace recovery=sbk::edge::rauc_activation_recovery;
    ActivationFixture fixture;fixture.intent.version=2;publish_installed(fixture);
    ASSERT_EQ(guarded_owner().prepare_activation(fixture.intent,fixture.intent.before),journal::Begin::published);
    const auto snapshot=guarded_owner().snapshot();
    const auto selected=recovery::choose(snapshot,{},fixture.intent.boot,fixture.intent.source,fixture.intent.before);
    EXPECT_EQ(selected.action,recovery::Action::retry_intent);ASSERT_TRUE(selected.intent);EXPECT_EQ(selected.intent,fixture.intent);
    EXPECT_EQ(sbk::edge::boot_effect_lab::hs(recovery::nonce(selected.intent->operation)),selected.intent->operation);
    EXPECT_EQ(recovery::choose(snapshot,{},"15000000-0000-0000-0000-000000000000",fixture.intent.source,fixture.intent.before).action,recovery::Action::observe);
    EXPECT_EQ(recovery::choose(snapshot,{},fixture.intent.boot,fixture.intent.source,fixture.intent.after).action,recovery::Action::observe);
    ASSERT_EQ(guarded_owner().prepare_activation_dispatch(1),journal::Begin::published);
    EXPECT_EQ(recovery::choose(guarded_owner().snapshot(),{},fixture.intent.boot,fixture.intent.source,fixture.intent.before).action,recovery::Action::observe);
    EXPECT_EQ(guarded_owner().prepare_activation_dispatch(1),journal::Begin::already_recorded);
}
TEST_F(RaucInstallJournal, LegacyIntentNeverClaimsAbsenceOfDispatchFromUnchangedNor) {
    namespace recovery=sbk::edge::rauc_activation_recovery;
    const ActivationFixture fixture;publish_installed(fixture);
    ASSERT_EQ(guarded_owner().prepare_activation(fixture.intent,fixture.intent.before),journal::Begin::published);
    EXPECT_EQ(recovery::choose(guarded_owner().snapshot(),{},fixture.intent.boot,fixture.intent.source,fixture.intent.before).action,recovery::Action::observe);
    EXPECT_THROW(guarded_owner().prepare_activation_dispatch(1),std::runtime_error);
}
TEST_F(RaucInstallJournal, DispatchWitnessIsBoundAndConsumedWithoutDisappearingBeforeReceipt) {
    ActivationFixture fixture;fixture.intent.version=2;publish_installed(fixture);
    ASSERT_EQ(guarded_owner().prepare_activation(fixture.intent,fixture.intent.before),journal::Begin::published);
    EXPECT_THROW(guarded_owner().complete_activation(1,fixture.intent.boot,fixture.intent.source,fixture.intent.after,true,false),std::runtime_error);
    ASSERT_EQ(guarded_owner().prepare_activation_dispatch(1),journal::Begin::published);
    const auto receipt=guarded_owner([&](auto){EXPECT_TRUE(std::filesystem::exists(root/"activation-1-receipt.next")||
        std::filesystem::exists(root/"activation-1-receipt.json"));}).complete_activation(1,fixture.intent.boot,fixture.intent.source,fixture.intent.after,true,false);
    EXPECT_EQ(receipt.outcome,activation::Readback::activated);EXPECT_FALSE(std::filesystem::exists(root/"activation-1-receipt.next"));
    EXPECT_EQ(guarded_owner().latest_activation()->receipt,receipt);
}
TEST_F(RaucInstallJournal, PartialUnpublishedDraftCanBeRemovedOnlyAfterExactPreimageAndHashCheck) {
    namespace recovery=sbk::edge::rauc_activation_recovery;
    const ActivationFixture fixture;publish_installed(fixture);put("activation-1-intent.next","{\"after\":");
    const auto draft=guarded_owner().activation_draft();ASSERT_TRUE(draft);
    const auto decision=recovery::choose(guarded_owner().snapshot(),draft,fixture.intent.boot,fixture.intent.source,fixture.intent.before);
    EXPECT_EQ(decision.action,recovery::Action::discard_partial);
    EXPECT_THROW(guarded_owner().abandon_partial_activation(fixture.intent.boot,fixture.intent.source,fixture.intent.after,decision.draft_sha256),std::runtime_error);
    EXPECT_THROW(guarded_owner().abandon_partial_activation(fixture.intent.boot,fixture.intent.source,fixture.intent.before,digest('f')),std::runtime_error);
    guarded_owner().abandon_partial_activation(fixture.intent.boot,fixture.intent.source,fixture.intent.before,decision.draft_sha256);
    EXPECT_FALSE(guarded_owner().snapshot().staging);EXPECT_FALSE(guarded_owner().latest_activation());
    put("activation-1-intent.next",activation::encode(fixture.intent));
    const auto complete=guarded_owner().activation_draft();ASSERT_TRUE(complete);
    EXPECT_EQ(recovery::choose(guarded_owner().snapshot(),complete,fixture.intent.boot,fixture.intent.source,fixture.intent.before).action,recovery::Action::retry_draft);
    EXPECT_THROW(guarded_owner().abandon_partial_activation(fixture.intent.boot,fixture.intent.source,fixture.intent.before,install::record::sha(*complete)),std::runtime_error);
}
TEST_F(RaucInstallJournal, BridgeReaderReportsVersion2ButCannotDeclareItAsAWriter) {
    namespace recovery=sbk::edge::rauc_activation_recovery;
    ActivationFixture fixture;fixture.intent.version=2;publish_installed(fixture);
    ASSERT_EQ(guarded_owner().prepare_activation(fixture.intent,fixture.intent.before),journal::Begin::published);
    const auto actual=inventory::capture(directory.get(),lease.get(),{},::geteuid(),::getegid(),inventory::FormatSet::guarded_install);
    ASSERT_TRUE(actual.install);EXPECT_EQ(actual.install->present[4],(readers::Range{2,2}));
    const auto bridge=readers::parse_install(readers::install_support_text);ASSERT_TRUE(bridge);
    EXPECT_TRUE(recovery::reader_floor(bridge,bridge,actual.install,2,false));EXPECT_FALSE(recovery::reader_floor(bridge,bridge,actual.install,2,true));
    auto writer=*bridge;writer.values[4].write=readers::Range{1,2};EXPECT_TRUE(recovery::reader_floor(writer,bridge,actual.install,2,true));
    auto old=*bridge;old.values[4].read=readers::Range{1,1};EXPECT_FALSE(recovery::reader_floor(writer,old,actual.install,2,true));
}

TEST_F(RaucInstallJournal, CompleteUnpublishedVersion2DraftIsInventoriedAndRetainsItsOperation) {
    namespace recovery=sbk::edge::rauc_activation_recovery;
    ActivationFixture fixture;fixture.intent.version=2;publish_installed(fixture);
    put("activation-1-intent.next",activation::encode(fixture.intent));
    const auto actual=inventory::capture(directory.get(),lease.get(),{},::geteuid(),::getegid(),inventory::FormatSet::guarded_install);
    ASSERT_TRUE(actual.install);EXPECT_TRUE(actual.install->staging);EXPECT_TRUE(actual.install->pending);
    EXPECT_EQ(actual.install->present[4],(readers::Range{2,2}));EXPECT_FALSE(actual.install->present[5]);
    const auto selected=recovery::choose(guarded_owner().snapshot(),guarded_owner().activation_draft(),
        fixture.intent.boot,fixture.intent.source,fixture.intent.before);
    EXPECT_EQ(selected.action,recovery::Action::retry_draft);EXPECT_EQ(selected.intent,fixture.intent);
    const auto bridge=readers::parse_install(readers::install_support_text);ASSERT_TRUE(bridge);
    EXPECT_FALSE(recovery::reader_floor(bridge,bridge,actual.install,2,true));
    ASSERT_EQ(guarded_owner().prepare_activation(fixture.intent,fixture.intent.before),journal::Begin::published);
    EXPECT_FALSE(guarded_owner().snapshot().staging);EXPECT_EQ(guarded_owner().latest_activation()->intent.operation,fixture.intent.operation);
}

TEST_F(RaucInstallJournal, ActivationHistoryBindsExactPublishedInstallReceiptBytes) {
    const ActivationFixture fixture;
    publish_installed(fixture);
    ASSERT_EQ(guarded_owner().prepare_activation(fixture.intent, fixture.intent.before), journal::Begin::published);
    put("install-1-receipt.json", install::encode_receipt(fixture.installed_receipt) + ' ');
    EXPECT_THROW(guarded_owner().latest_activation(), std::runtime_error);
    put("install-1-receipt.json", install::encode_receipt(fixture.installed_receipt));
    auto unexpected = fixture.intent;
    unexpected.generation = 2;
    put("activation-2-intent.json", activation::encode(unexpected));
    EXPECT_THROW(guarded_owner().latest(), std::runtime_error);
}

TEST_P(RaucInstallJournalCut, ActivationIntentOnlyGrantsFromAFreshDurablePublish) {
    const ActivationFixture fixture;
    publish_installed(fixture);
    EXPECT_THROW(guarded_owner([this](auto step) { if (step == GetParam()) { throw std::runtime_error("cut"); } })
        .prepare_activation(fixture.intent, fixture.intent.before), std::runtime_error);
    const bool published = std::filesystem::exists(root / "activation-1-intent.json");
    EXPECT_EQ(guarded_owner().prepare_activation(fixture.intent, fixture.intent.before),
              published ? journal::Begin::already_recorded : journal::Begin::published);
    EXPECT_FALSE(std::filesystem::exists(root / "activation-1-intent.next"));
    EXPECT_EQ(guarded_owner().prepare_activation(fixture.intent, fixture.intent.before), journal::Begin::already_recorded);
}

TEST_P(RaucInstallJournalCut, ActivationReceiptSupportsAuditAndRebootReconciliation) {
    const ActivationFixture fixture;
    publish_installed(fixture);
    ASSERT_EQ(guarded_owner().prepare_activation(fixture.intent, fixture.intent.before), journal::Begin::published);
    EXPECT_THROW(guarded_owner([this](auto step) { if (step == GetParam()) { throw std::runtime_error("cut"); } })
        .complete_activation(1, fixture.intent.boot, fixture.installed.source, fixture.intent.after, true, false), std::runtime_error);
    const auto current = guarded_owner().latest_activation();
    ASSERT_TRUE(current);
    if (current->receipt) {
        EXPECT_EQ(current->receipt->outcome, activation::Readback::activated);
        return;
    }
    auto state = slots::variables(fixture.after);
    state["BOOT_B_LEFT"] = "0";
    const auto observed = nor::activation_stamp(seal_state(state), {Slot::a});
    const auto receipt = guarded_owner().complete_activation(1, "15000000-0000-0000-0000-000000000000", Slot::b, observed, true, true);
    EXPECT_TRUE(receipt.recovered);
    EXPECT_EQ(receipt.outcome, activation::Readback::activated);
    EXPECT_FALSE(std::filesystem::exists(root / "activation-1-receipt.next"));
    EXPECT_EQ(guarded_owner().prepare_activation(fixture.intent, fixture.intent.before), journal::Begin::already_recorded);
}
TEST_P(RaucInstallJournalCut, DispatchWitnessCutsAlwaysPreventAnotherGrant) {
    namespace recovery=sbk::edge::rauc_activation_recovery;
    ActivationFixture fixture;fixture.intent.version=2;publish_installed(fixture);
    ASSERT_EQ(guarded_owner().prepare_activation(fixture.intent,fixture.intent.before),journal::Begin::published);
    auto writer=guarded_owner([this](auto step){if(step==GetParam()){throw std::runtime_error("cut");}});
    if(GetParam()==journal::PublishStep::renamed){EXPECT_EQ(writer.prepare_activation_dispatch(1),journal::Begin::published);}
    else{EXPECT_THROW(writer.prepare_activation_dispatch(1),std::runtime_error);}
    EXPECT_TRUE(std::filesystem::exists(root/"activation-1-receipt.next"));
    EXPECT_EQ(guarded_owner().prepare_activation_dispatch(1),journal::Begin::already_recorded);
    EXPECT_EQ(recovery::choose(guarded_owner().snapshot(),{},fixture.intent.boot,fixture.intent.source,fixture.intent.before).action,recovery::Action::observe);
    const auto done=guarded_owner().complete_activation(1,fixture.intent.boot,fixture.intent.source,fixture.intent.before,true,true);
    EXPECT_EQ(done.outcome,activation::Readback::unchanged);EXPECT_TRUE(done.recovered);
}
TEST_P(RaucInstallJournalCut, Protocol2ReceiptCutsKeepWitnessOrCommittedReceiptAcrossReboot) {
    ActivationFixture fixture;fixture.intent.version=2;publish_installed(fixture);
    ASSERT_EQ(guarded_owner().prepare_activation(fixture.intent,fixture.intent.before),journal::Begin::published);
    ASSERT_EQ(guarded_owner().prepare_activation_dispatch(1),journal::Begin::published);
    EXPECT_THROW(guarded_owner([this](auto step){if(step==GetParam()){throw std::runtime_error("cut");}})
        .complete_activation(1,fixture.intent.boot,fixture.intent.source,fixture.intent.after,true,false),std::runtime_error);
    EXPECT_TRUE(std::filesystem::exists(root/"activation-1-receipt.next")||std::filesystem::exists(root/"activation-1-receipt.json"));
    const auto current=guarded_owner().latest_activation();ASSERT_TRUE(current);
    if(current->receipt){EXPECT_EQ(current->receipt->outcome,activation::Readback::activated);return;}
    const slots::SlotRoles roles{fixture.installed.source};auto vars=slots::variables(fixture.after);vars[roles.target().counter]="0";
    const auto after=nor::activation_stamp(seal_state(vars),roles);
    const auto done=guarded_owner().complete_activation(1,"15000000-0000-0000-0000-000000000000",fixture.installed.target,after,true,true);
    EXPECT_EQ(done.outcome,activation::Readback::activated);EXPECT_TRUE(done.recovered);
    EXPECT_FALSE(std::filesystem::exists(root/"activation-1-receipt.next"));
}
TEST_P(RaucInstallJournalCut, ProcessDeathDuringProtocol2ReceiptCannotEraseDispatchPresence) {
    ActivationFixture fixture;fixture.intent.version=2;publish_installed(fixture);
    ASSERT_EQ(guarded_owner().prepare_activation(fixture.intent,fixture.intent.before),journal::Begin::published);
    ASSERT_EQ(guarded_owner().prepare_activation_dispatch(1),journal::Begin::published);
    const auto child=::fork();ASSERT_GE(child,0);
    if(child==0){
        (void)guarded_owner([this](auto step){if(step==GetParam()){::_exit(86);}})
            .complete_activation(1,fixture.intent.boot,fixture.intent.source,fixture.intent.after,true,false);::_exit(0);
    }
    int status{};ASSERT_EQ(::waitpid(child,&status,0),child);ASSERT_TRUE(WIFEXITED(status));EXPECT_EQ(WEXITSTATUS(status),86);
    EXPECT_TRUE(std::filesystem::exists(root/"activation-1-receipt.next")||std::filesystem::exists(root/"activation-1-receipt.json"));
    const auto state=guarded_owner().snapshot();ASSERT_TRUE(state.latest_activation);
    if(!state.latest_activation->receipt){
        EXPECT_EQ(guarded_owner().prepare_activation_dispatch(1),journal::Begin::already_recorded);
        EXPECT_EQ(guarded_owner().complete_activation(1,fixture.intent.boot,fixture.intent.source,fixture.intent.after,true,true).outcome,activation::Readback::activated);
    }
}
TEST_F(RaucInstallJournal, ForeignCompleteDispatchWitnessCannotBeReplacedAsPartialReceipt) {
    ActivationFixture fixture;fixture.intent.version=2;publish_installed(fixture);
    ASSERT_EQ(guarded_owner().prepare_activation(fixture.intent,fixture.intent.before),journal::Begin::published);
    ASSERT_EQ(guarded_owner().prepare_activation_dispatch(1),journal::Begin::published);
    auto foreign=fixture.intent;foreign.operation=std::string(32,'f');
    put("activation-1-receipt.next",activation::dispatch_pending(activation::encode(foreign)));
    EXPECT_THROW(guarded_owner().complete_activation(1,fixture.intent.boot,fixture.intent.source,fixture.intent.after,true,true),std::runtime_error);
    EXPECT_TRUE(std::filesystem::exists(root/"activation-1-receipt.next"));EXPECT_FALSE(std::filesystem::exists(root/"activation-1-receipt.json"));
}
TEST_F(RaucInstallJournal, ProtectedRetryLogAppendsAndRejectsUnsafeAliasModeOrOversize) {
    const auto operation=std::string(32,'a');auto first=guard::open_guard_log(directory.get(),operation,false,::geteuid(),::getegid());
    sbk::edge::boot_effect_lab::write_all(first.get(),"first\n");
    EXPECT_THROW(guard::open_guard_log(directory.get(),operation,false,::geteuid(),::getegid()),std::runtime_error);
    auto second=guard::open_guard_log(directory.get(),operation,true,::geteuid(),::getegid());
    sbk::edge::boot_effect_lab::write_all(second.get(),"second\n");
    const auto name="guard-disarm-"+operation+".log";EXPECT_EQ(sbk::edge::boot_effect_lab::read_file((root/name).c_str(),64),"first\nsecond\n");
    ASSERT_EQ(::fchmod(first.get(),0644),0);EXPECT_THROW(guard::open_guard_log(directory.get(),operation,true,::geteuid(),::getegid()),std::runtime_error);
    ASSERT_EQ(::fchmod(first.get(),0600),0);ASSERT_EQ(::ftruncate(first.get(),64*1024+1),0);
    EXPECT_THROW(guard::open_guard_log(directory.get(),operation,true,::geteuid(),::getegid()),std::runtime_error);
    const auto alias="guard-disarm-"+std::string(32,'b')+".log";ASSERT_EQ(::symlink(name.c_str(),(root/alias).c_str()),0);
    EXPECT_THROW(guard::open_guard_log(directory.get(),std::string(32,'b'),true,::geteuid(),::getegid()),std::runtime_error);
}

class DispatchRoot {
public:
    DispatchRoot(){char pattern[]="/tmp/sbk-dispatch-resource-XXXXXX";const auto* made=::mkdtemp(pattern);
        if(!made){throw std::runtime_error("dispatch fixture root");}path=made;
        directory=journal::Fd(::open(path.c_str(),O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC));
        lease=journal::Fd(::openat(directory.get(),"owner.lock",O_RDWR|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0600));
        if(directory.get()<0||lease.get()<0||::flock(lease.get(),LOCK_EX|LOCK_NB)){throw std::runtime_error("dispatch fixture lease");}}
    ~DispatchRoot(){lease.reset();directory.reset();std::error_code ignored;std::filesystem::remove_all(path,ignored);}
    auto source(const activation::Intent& intent) const{return path/("dispatch-"+intent.operation+".reserve");}
    auto manifest(const activation::Intent& intent) const{return path/("dispatch-"+intent.operation+".json");}
    static struct stat info(const std::filesystem::path& path){struct stat value{};if(::stat(path.c_str(),&value)){throw std::runtime_error("dispatch fixture stat");}return value;}
    static void write(const std::filesystem::path& path,std::string_view bytes){std::ofstream output(path,std::ios::binary|std::ios::trunc);output.write(bytes.data(),static_cast<std::streamsize>(bytes.size()));output.close();
        if(!output||::chmod(path.c_str(),0600)){throw std::runtime_error("dispatch fixture bytes");}}
    std::filesystem::path path; journal::Fd directory,lease;
};
namespace health_capacity=sbk::edge::rauc_health_capacity;
class RaucHealthCapacity:public RaucInstallJournal {
protected:
    using Bank=health_capacity::Bank;
    using Role=Bank::Role;
    void SetUp() override {RaucInstallJournal::SetUp();if(HasFatalFailure()){return;}publish_installed(installed);}
    void reserve(std::size_t count=1){bank=Bank::reserve(guarded_owner(),resources.directory.get(),resources.lease.get(),count);}
    void activate(){const auto owner=guarded_owner();ASSERT_EQ(owner.prepare_activation(installed.intent,installed.intent.before),journal::Begin::published);
        (void)owner.complete_activation(1,installed.intent.boot,installed.installed.source,installed.intent.after,true,false);}
    void bind(){session=bank->bind(install::Json::parse(health.health_intent));}
    plan_store::Journal reserved_plans(journal::Journal::Cut cut={}){
        return {directory.get(),lease.get(),::geteuid(),::getegid(),std::move(cut),journal::FallbackPolicy::reject,session.get()};
    }
    void prepare(){ASSERT_EQ(reserved_plans().publish_intent(install::Json::parse(health.health_intent)),journal::Begin::published);
        ASSERT_EQ(reserved_plans().prepare(planned_health(health)),journal::Begin::published);}
    void reopen(){session.reset();bank.reset();bank=Bank::reopen(guarded_owner(),resources.directory.get(),resources.lease.get());session=bank->find(health.operation);}
    auto source(Role role)const{constexpr std::array names{"binding","intent","plan","receipt","outcome","good"};return resources.path/("s0-"+std::string(names.at(static_cast<std::size_t>(role)))+".reserve");}
    auto original(Role role)const{return bank->inode(0,role);}
    ActivationFixture installed;
    HealthFixture health{installed,Slot::b,2,5};
    DispatchRoot resources;
    std::unique_ptr<Bank> bank;
    std::unique_ptr<Bank::Session> session;
};
class RaucHealthCapacityCut:public RaucHealthCapacity,public ::testing::WithParamInterface<journal::PublishStep>{};
class RaucHealthPreinstall:public RaucInstallJournal {
protected:
    using Bank=sbk::edge::rauc_health_capacity::Bank;
    void reserve(journal::Journal::Cut cut={}){bank=Bank::preallocate(guarded_owner(),resources.directory.get(),resources.lease.get(),installed.installed,2,std::move(cut));}
    void reopen(){bank.reset();bank=Bank::reopen_preallocated(guarded_owner(),resources.directory.get(),resources.lease.get());}
    ActivationFixture installed;DispatchRoot resources;std::unique_ptr<Bank> bank;
};
class RaucHealthPreinstallCut:public RaucHealthPreinstall,public ::testing::WithParamInterface<journal::PublishStep>{};
TEST_F(RaucHealthPreinstall, NativeOpenRequiresExistingPreinstallBankAndKeepsTheStateNamePinned) {
    reserve();publish_installed(installed);bank->seal_installed();const auto original=bank->inode(0,Bank::Role::receipt);bank.reset();resources.lease.reset();
    DispatchRoot state;const auto target=state.path/Bank::directory_name(1);std::filesystem::rename(resources.path,target);resources.path=target;
    bank=Bank::open_preinstalled(guarded_owner(),state.directory.get(),1);EXPECT_EQ(bank->inode(0,Bank::Role::receipt),original);bank->revalidate_resources();
    const auto moved=state.path/"renamed";std::filesystem::rename(target,moved);resources.path=moved;
    EXPECT_THROW(bank->revalidate_resources(),std::runtime_error);bank.reset();
}
TEST_F(RaucHealthPreinstall, NativeOpenCannotCreateMissingBankOrLockOrAcceptSymlink) {
    DispatchRoot state;const auto target=state.path/Bank::directory_name(1);
    EXPECT_THROW(Bank::open_preinstalled(guarded_owner(),state.directory.get(),1),std::runtime_error);EXPECT_FALSE(std::filesystem::exists(target));
    reserve();publish_installed(installed);bank->seal_installed();bank.reset();resources.lease.reset();std::filesystem::rename(resources.path,target);resources.path=target;
    ASSERT_TRUE(std::filesystem::remove(target/"owner.lock"));
    EXPECT_THROW(Bank::open_preinstalled(guarded_owner(),state.directory.get(),1),std::runtime_error);EXPECT_FALSE(std::filesystem::exists(target/"owner.lock"));
    const auto link=state.path/Bank::directory_name(2);std::filesystem::create_directory_symlink(target,link);
    EXPECT_THROW(Bank::open_preinstalled(guarded_owner(),state.directory.get(),2),std::runtime_error);
}
TEST_F(RaucHealthPreinstall, NativeOpenRejectsPostInstallLegacyBankEvenWithValidProtectedRecords) {
    publish_installed(installed);bank=Bank::reserve(guarded_owner(),resources.directory.get(),resources.lease.get(),2);bank.reset();resources.lease.reset();
    DispatchRoot state;const auto target=state.path/Bank::directory_name(1);std::filesystem::rename(resources.path,target);resources.path=target;
    const auto inode=DispatchRoot::info(target/"manifest.json").st_ino;
    EXPECT_THROW(Bank::open_preinstalled(guarded_owner(),state.directory.get(),1),std::runtime_error);
    EXPECT_EQ(DispatchRoot::info(target/"manifest.json").st_ino,inode);EXPECT_FALSE(std::filesystem::exists(target/"preallocation.json"));
}
TEST_F(RaucHealthPreinstall, NativeOpenRejectsAnExistingLiveLeaseAndAnUnsafeStateRoot) {
    reserve();publish_installed(installed);bank->seal_installed();bank.reset();DispatchRoot state;
    const auto target=state.path/Bank::directory_name(1);std::filesystem::rename(resources.path,target);resources.path=target;
    EXPECT_THROW(Bank::open_preinstalled(guarded_owner(),state.directory.get(),1),std::runtime_error);resources.lease.reset();
    ASSERT_EQ(::chmod(state.path.c_str(),0777),0);EXPECT_THROW(Bank::open_preinstalled(guarded_owner(),state.directory.get(),1),std::runtime_error);
    ASSERT_EQ(::chmod(state.path.c_str(),0700),0);bank=Bank::open_preinstalled(guarded_owner(),state.directory.get(),1);bank.reset();
}
TEST_F(RaucHealthPreinstall, NativeOpenedBankDetectsAReplacedUnusedRoleBeforeTheNextIntent) {
    reserve();publish_installed(installed);bank->seal_installed();bank.reset();resources.lease.reset();DispatchRoot state;
    const auto target=state.path/Bank::directory_name(1);std::filesystem::rename(resources.path,target);resources.path=target;
    bank=Bank::open_preinstalled(guarded_owner(),state.directory.get(),1);const auto path=target/"s0-intent.reserve",saved=target/"saved";
    std::filesystem::rename(path,saved);DispatchRoot::write(path,"");std::filesystem::remove(saved);
    const journal::Fd file(::open(path.c_str(),O_RDWR|O_NOFOLLOW|O_CLOEXEC));ASSERT_GE(file.get(),0);ASSERT_EQ(::fallocate(file.get(),FALLOC_FL_KEEP_SIZE,0,4096),0);
    EXPECT_THROW(bank->revalidate_resources(),std::runtime_error);bank.reset();
}
TEST_F(RaucHealthPreinstall, PreservePolicyCannotDeleteReservedIntentStageWithoutAPublisherSession) {
    publish_installed(installed);const auto operation=std::string(32,'a'),name="healthy-"+operation+"-intent.next";put(name,"{");
    const auto inode=DispatchRoot::info(root/name).st_ino;
    EXPECT_THROW(health_plans().discard_ungranted_intent_stages(plan_store::IntentStagePolicy::preserve_reserved),std::runtime_error);
    EXPECT_EQ(DispatchRoot::info(root/name).st_ino,inode);
    EXPECT_EQ(health_plans().discard_ungranted_intent_stages(),1U);EXPECT_FALSE(std::filesystem::exists(root/name));
}
TEST_F(RaucHealthPreinstall, NativeOpenedBankPublishesAndRecoversHealthThroughTheOriginalRoleFiles) {
    reserve();publish_installed(installed);bank->seal_installed();const auto receipt_inode=bank->inode(0,Bank::Role::receipt),good_inode=bank->inode(0,Bank::Role::good);
    bank.reset();resources.lease.reset();DispatchRoot state;const auto target=state.path/Bank::directory_name(1);
    std::filesystem::rename(resources.path,target);resources.path=target;bank=Bank::open_preinstalled(guarded_owner(),state.directory.get(),1);
    const auto owner=guarded_owner();ASSERT_EQ(owner.prepare_activation(installed.intent,installed.intent.before),journal::Begin::published);
    (void)owner.complete_activation(1,installed.intent.boot,installed.installed.source,installed.intent.after,true,false);
    HealthFixture health{installed,Slot::b,2,5};
    {
        auto session=bank->bind(install::Json::parse(health.health_intent));
        plan_store::Journal plans(directory.get(),lease.get(),::geteuid(),::getegid(),{},journal::FallbackPolicy::reject,session.get());
        ASSERT_EQ(plans.publish_intent(install::Json::parse(health.health_intent)),journal::Begin::published);
        ASSERT_EQ(plans.prepare(planned_health(health)),journal::Begin::published);
    }
    bank.reset();bank=Bank::open_preinstalled(guarded_owner(),state.directory.get(),1);
    {
        auto session=bank->find(health.operation);plan_store::Journal plans(directory.get(),lease.get(),::geteuid(),::getegid(),{},journal::FallbackPolicy::reject,session.get());
        EXPECT_EQ(plans.recover(health.operation,planned_observation(health,health.sector,health.boot),true).at("phase"),"confirmed");
    }
    EXPECT_EQ(static_cast<std::uint64_t>(DispatchRoot::info(root/("healthy-"+health.operation+"-receipt.json")).st_ino),receipt_inode);
    EXPECT_EQ(static_cast<std::uint64_t>(DispatchRoot::info(root/"last-good-1-1.json").st_ino),good_inode);bank->revalidate_resources();
    const auto receipt=root/("healthy-"+health.operation+"-receipt.json"),old=root/"saved";std::filesystem::rename(receipt,old);
    std::filesystem::copy_file(old,receipt);ASSERT_EQ(::chmod(receipt.c_str(),0600),0);std::filesystem::remove(old);
    EXPECT_THROW(bank->revalidate_resources(),std::runtime_error);bank.reset();
}
TEST_F(RaucHealthPreinstall, NativeSessionRechecksCompletionExtentAfterPlanBeforeAnyEffect) {
    reserve();publish_installed(installed);bank->seal_installed();bank.reset();resources.lease.reset();DispatchRoot state;
    const auto target=state.path/Bank::directory_name(1);std::filesystem::rename(resources.path,target);resources.path=target;
    bank=Bank::open_preinstalled(guarded_owner(),state.directory.get(),1);const auto owner=guarded_owner();
    ASSERT_EQ(owner.prepare_activation(installed.intent,installed.intent.before),journal::Begin::published);
    (void)owner.complete_activation(1,installed.intent.boot,installed.installed.source,installed.intent.after,true,false);
    {
        HealthFixture health{installed,Slot::b,2,5};auto session=bank->bind(install::Json::parse(health.health_intent));
        plan_store::Journal plans(directory.get(),lease.get(),::geteuid(),::getegid(),{},journal::FallbackPolicy::reject,session.get());
        ASSERT_EQ(plans.publish_intent(install::Json::parse(health.health_intent)),journal::Begin::published);
        ASSERT_EQ(plans.prepare(planned_health(health)),journal::Begin::published);session->check_completion_capacity();
        const auto path=target/"s0-receipt.reserve";const journal::Fd file(::open(path.c_str(),O_RDWR|O_NOFOLLOW|O_CLOEXEC));ASSERT_GE(file.get(),0);
        ASSERT_EQ(::ftruncate(file.get(),1),0);ASSERT_EQ(::ftruncate(file.get(),0),0);ASSERT_EQ(DispatchRoot::info(path).st_blocks,0);
        EXPECT_THROW(session->check_completion_capacity(),std::runtime_error);
        EXPECT_THROW(bank->revalidate_resources(),std::runtime_error);EXPECT_EQ(DispatchRoot::info(path).st_blocks,0);
        EXPECT_FALSE(plans.receipt(health.operation));
    }
    bank.reset();
}
TEST_F(RaucHealthPreinstall, ReservesBeforeAnyDisarmAndSealsTheOriginalManifestAfterActualInstall) {
    const auto entries=guarded_owner().snapshot().entries;reserve();EXPECT_EQ(guarded_owner().snapshot().entries,entries);
    std::ifstream preallocation_input(resources.path/"preallocation.json",std::ios::binary);ASSERT_TRUE(preallocation_input.is_open());
    const std::string preallocation_raw{std::istreambuf_iterator<char>(preallocation_input),{}};
    const auto preallocation_sha=bank->preallocation_sha256();EXPECT_EQ(preallocation_sha,install::record::sha(preallocation_raw));
    const auto manifest=DispatchRoot::info(resources.path/"manifest.next");EXPECT_EQ(manifest.st_size,0);EXPECT_GE(manifest.st_blocks*512,static_cast<off_t>(Bank::manifest_limit));
    const auto receipt=bank->inode(0,Bank::Role::receipt);EXPECT_THROW(bank->seal_installed(),std::runtime_error);
    reopen();EXPECT_EQ(bank->inode(0,Bank::Role::receipt),receipt);publish_installed(installed);bank->seal_installed();bank.reset();
    bank=Bank::reopen(guarded_owner(),resources.directory.get(),resources.lease.get());EXPECT_EQ(bank->inode(0,Bank::Role::receipt),receipt);
    EXPECT_EQ(bank->preallocation_sha256(),preallocation_sha);
    EXPECT_EQ(DispatchRoot::info(resources.path/"manifest.json").st_ino,manifest.st_ino);EXPECT_EQ(bank->generation(),1U);
    EXPECT_THROW(Bank::reserve(guarded_owner(),resources.directory.get(),resources.lease.get(),2),std::runtime_error);
}
TEST_F(RaucHealthPreinstall, CannotCreateAfterDisarmOrInstallAndCannotSealForeignRequest) {
    reserve();auto different=installed;different.installed.job=std::string(32,'d');
    EXPECT_THROW(Bank::preallocate(guarded_owner(),resources.directory.get(),resources.lease.get(),different.installed,2),std::runtime_error);
    publish_installed(different);EXPECT_THROW(bank->seal_installed(),std::runtime_error);
    DispatchRoot late;EXPECT_THROW(Bank::preallocate(guarded_owner(),late.directory.get(),late.lease.get(),installed.installed,2),std::runtime_error);
    EXPECT_FALSE(std::filesystem::exists(late.path/"preallocation.json"));
}
TEST_F(RaucHealthPreinstall, ReopenNeverRepairsMissingOrSameBytesReplacementCapacity) {
    reserve();const auto source=resources.path/"s0-receipt.reserve",saved=resources.path/"saved";
    bank.reset();std::filesystem::rename(source,saved);
    EXPECT_THROW(Bank::reopen_preallocated(guarded_owner(),resources.directory.get(),resources.lease.get()),std::runtime_error);
    EXPECT_FALSE(std::filesystem::exists(source));std::filesystem::rename(saved,source);reopen();bank.reset();
    std::filesystem::rename(source,saved);DispatchRoot::write(source,"");
    const journal::Fd file(::open(source.c_str(),O_RDWR|O_NOFOLLOW|O_CLOEXEC));ASSERT_GE(file.get(),0);ASSERT_EQ(::fallocate(file.get(),FALLOC_FL_KEEP_SIZE,0,4096),0);
    std::filesystem::remove(saved);EXPECT_THROW(Bank::reopen_preallocated(guarded_owner(),resources.directory.get(),resources.lease.get()),std::runtime_error);
}
TEST_F(RaucHealthPreinstall, LostManifestExtentBeforeInstallCannotBeReallocatedBySeal) {
    reserve();publish_installed(installed);const auto path=resources.path/"manifest.next";
    const journal::Fd file(::open(path.c_str(),O_RDWR|O_NOFOLLOW|O_CLOEXEC));ASSERT_GE(file.get(),0);
    ASSERT_EQ(::ftruncate(file.get(),1),0);ASSERT_EQ(::ftruncate(file.get(),0),0);ASSERT_EQ(DispatchRoot::info(path).st_blocks,0);
    EXPECT_THROW(bank->seal_installed(),std::runtime_error);EXPECT_EQ(DispatchRoot::info(path).st_blocks,0);
    EXPECT_FALSE(std::filesystem::exists(resources.path/"manifest.json"));
}
TEST_F(RaucHealthPreinstall, ArmedTargetPreimageIsBoundSeparatelyFromTheInstalledPostDisarmStamp) {
    auto request=installed.installed;request.nor_before={digest('7'),digest('8'),2,3};
    bank=Bank::preallocate(guarded_owner(),resources.directory.get(),resources.lease.get(),request,2);
    const auto owner=guarded_owner();const auto disable=disarm::bind(installed.installed,std::string(32,'c'),digest('e'),request.nor_before);
    ASSERT_EQ(owner.prepare_disarm(disable,disable.before),journal::DisarmBegin::write_required);
    (void)owner.complete_disarm(1,disable.boot,disable.source,disable.after,true,false);
    ASSERT_EQ(owner.prepare(installed.installed,observe(installed.installed,installed.installed.target_before_sha256)),journal::Begin::published);
    (void)owner.complete(1,observe(installed.installed,installed.installed.candidate_sha256),true,false);
    reopen();bank->seal_installed();bank.reset();EXPECT_TRUE(Bank::reopen(guarded_owner(),resources.directory.get(),resources.lease.get()));
}
TEST_F(RaucHealthPreinstall, PendingChecksRejectLostCapacityAndWrongOwnerWithoutAllocating) {
    reserve();bank->check_pending();DispatchRoot foreign;
    EXPECT_THROW(Bank::reopen_preallocated(guarded_owner(),foreign.directory.get(),foreign.lease.get()),std::runtime_error);
    const auto path=resources.path/"s1-good.reserve";const journal::Fd file(::open(path.c_str(),O_RDWR|O_NOFOLLOW|O_CLOEXEC));ASSERT_GE(file.get(),0);
    ASSERT_EQ(::ftruncate(file.get(),1),0);ASSERT_EQ(::ftruncate(file.get(),0),0);ASSERT_EQ(DispatchRoot::info(path).st_blocks,0);
    EXPECT_THROW(bank->check_pending(),std::runtime_error);EXPECT_EQ(DispatchRoot::info(path).st_blocks,0);
}
TEST_F(RaucHealthPreinstall, SealedManifestAndLedgerAreBoundToTheOriginalInodesAndRequest) {
    reserve();publish_installed(installed);bank->seal_installed();bank.reset();
    const auto path=resources.path/"manifest.json",saved=resources.path/"old";std::filesystem::rename(path,saved);
    std::filesystem::copy_file(saved,path);ASSERT_EQ(::chmod(path.c_str(),0600),0);std::filesystem::remove(saved);
    EXPECT_THROW(Bank::reopen(guarded_owner(),resources.directory.get(),resources.lease.get()),std::runtime_error);
}
TEST_F(RaucHealthPreinstall, UnexpectedBindingAndParallelManifestStageFailClosed) {
    reserve();DispatchRoot::write(resources.path/"s0-binding.json","{}");
    EXPECT_THROW(bank->check_pending(),std::runtime_error);
    EXPECT_THROW(Bank::reopen_preallocated(guarded_owner(),resources.directory.get(),resources.lease.get()),std::runtime_error);
    ASSERT_TRUE(std::filesystem::remove(resources.path/"s0-binding.json"));publish_installed(installed);bank->seal_installed();
    DispatchRoot::write(resources.path/"manifest.next","");bank.reset();
    EXPECT_THROW(Bank::reopen(guarded_owner(),resources.directory.get(),resources.lease.get()),std::runtime_error);
}
TEST_F(RaucHealthPreinstall, ProcessDeathBeforeLedgerCommitRetainsPreallocatedInodesBeforeAnyEffect) {
    const auto child=::fork();ASSERT_GE(child,0);
    if(child==0){try{reserve([](auto step){if(step==journal::PublishStep::file_synced){::_exit(101);}});}catch(...){::_exit(102);}::_exit(103);}
    int status{};ASSERT_EQ(::waitpid(child,&status,0),child);ASSERT_TRUE(WIFEXITED(status));ASSERT_EQ(WEXITSTATUS(status),101);
    const auto inode=DispatchRoot::info(resources.path/"manifest.next").st_ino;reserve();
    EXPECT_EQ(DispatchRoot::info(resources.path/"manifest.next").st_ino,inode);EXPECT_FALSE(guarded_owner().snapshot().latest_disarm);
    publish_installed(installed);bank->seal_installed();EXPECT_EQ(DispatchRoot::info(resources.path/"manifest.json").st_ino,inode);
}
TEST_F(RaucHealthPreinstall, ProcessDeathAfterSealFileSyncReopensTheExactManifestWithoutReinstall) {
    reserve();publish_installed(installed);const auto inode=DispatchRoot::info(resources.path/"manifest.next").st_ino;
    const auto child=::fork();ASSERT_GE(child,0);
    if(child==0){try{bank->seal_installed([](auto step){if(step==journal::PublishStep::file_synced){::_exit(101);}});}catch(...){::_exit(102);}::_exit(103);}
    int status{};ASSERT_EQ(::waitpid(child,&status,0),child);ASSERT_TRUE(WIFEXITED(status));ASSERT_EQ(WEXITSTATUS(status),101);
    const auto receipt=guarded_owner().latest()->receipt;reopen();bank->seal_installed();
    EXPECT_EQ(DispatchRoot::info(resources.path/"manifest.json").st_ino,inode);EXPECT_EQ(guarded_owner().latest()->receipt,receipt);
}
TEST_F(RaucHealthPreinstall, SealedBankFeedsExistingHealthPlanAndRecoveryWithoutNewRoleFiles) {
    reserve();publish_installed(installed);bank->seal_installed();const auto owner=guarded_owner();
    ASSERT_EQ(owner.prepare_activation(installed.intent,installed.intent.before),journal::Begin::published);
    (void)owner.complete_activation(1,installed.intent.boot,installed.installed.source,installed.intent.after,true,false);
    HealthFixture health{installed,Slot::b,2,5};auto session=bank->bind(install::Json::parse(health.health_intent));
    plan_store::Journal plans(directory.get(),lease.get(),::geteuid(),::getegid(),{},journal::FallbackPolicy::reject,session.get());
    ASSERT_EQ(plans.publish_intent(install::Json::parse(health.health_intent)),journal::Begin::published);
    ASSERT_EQ(plans.prepare(planned_health(health)),journal::Begin::published);
    EXPECT_EQ(plans.recover(health.operation,planned_observation(health,health.sector,health.boot),true).at("phase"),"confirmed");
    session.reset();bank.reset();bank=Bank::reopen(guarded_owner(),resources.directory.get(),resources.lease.get());EXPECT_TRUE(bank->find(health.operation));
}
TEST_P(RaucHealthPreinstallCut, FactoryCutResumesOnlyBeforeEffectsAndKeepsSourceInodes) {
    EXPECT_THROW(reserve([&](auto step){if(step==GetParam()){throw std::runtime_error("cut");}}),std::runtime_error);
    const auto inode=DispatchRoot::info(resources.path/"s0-binding.reserve").st_ino;reserve();
    EXPECT_EQ(static_cast<ino_t>(bank->inode(0,Bank::Role::binding)),inode);publish_installed(installed);bank->seal_installed();
}
TEST_P(RaucHealthPreinstallCut, SealCutReopensTheSameReservedManifestWithoutAllocatingReplacement) {
    reserve();const auto inode=DispatchRoot::info(resources.path/"manifest.next").st_ino;publish_installed(installed);
    EXPECT_THROW(bank->seal_installed([&](auto step){if(step==GetParam()){throw std::runtime_error("cut");}}),std::runtime_error);bank.reset();
    if(std::filesystem::exists(resources.path/"manifest.json")){bank=Bank::reopen(guarded_owner(),resources.directory.get(),resources.lease.get());}
    else{reopen();bank->seal_installed();}
    EXPECT_EQ(DispatchRoot::info(resources.path/"manifest.json").st_ino,inode);
}
INSTANTIATE_TEST_SUITE_P(AllCuts,RaucHealthPreinstallCut,::testing::Values(journal::PublishStep::created,journal::PublishStep::written,
    journal::PublishStep::file_synced,journal::PublishStep::renamed,journal::PublishStep::directory_synced));
TEST_F(RaucHealthCapacity, BankKeepsActualExtentsBeforeActivationAndCannotBeMintedAfterGrant) {
    reserve(2);EXPECT_EQ(bank->sessions(),2U);EXPECT_EQ(bank->generation(),1U);
    for(const auto role:{Role::binding,Role::intent,Role::plan,Role::receipt,Role::outcome,Role::good}){
        const auto value=DispatchRoot::info(source(role));EXPECT_EQ(value.st_size,0);EXPECT_EQ(static_cast<std::uint64_t>(value.st_ino),original(role));
        EXPECT_GE(static_cast<std::uint64_t>(value.st_blocks)*512U,role==Role::binding?Bank::binding_capacity:install::max_record_bytes);
    }
    const auto inode=original(Role::receipt);bank.reset();bank=Bank::reopen(guarded_owner(),resources.directory.get(),resources.lease.get());EXPECT_EQ(original(Role::receipt),inode);
    EXPECT_THROW(bank->bind(install::Json::parse(health.health_intent)),std::runtime_error);activate();
    EXPECT_THROW(Bank::reserve(guarded_owner(),resources.directory.get(),resources.lease.get(),2),std::runtime_error);
}
TEST_F(RaucHealthCapacity, FullHealthRecoveryUsesReservedInodesForIntentPlanReceiptAndLastGood) {
    reserve();activate();bind();const auto intent=original(Role::intent),plan=original(Role::plan),receipt=original(Role::receipt),good_inode=original(Role::good);
    prepare();const auto done=reserved_plans().recover(health.operation,planned_observation(health,health.sector,health.boot),true);
    EXPECT_EQ(done.at("phase"),"confirmed");const auto prefix="healthy-"+health.operation+'-';
    EXPECT_EQ(static_cast<std::uint64_t>(DispatchRoot::info(root/(prefix+"intent.json")).st_ino),intent);
    EXPECT_EQ(static_cast<std::uint64_t>(DispatchRoot::info(root/("health-plan-"+health.operation+".json")).st_ino),plan);
    EXPECT_EQ(static_cast<std::uint64_t>(DispatchRoot::info(root/(prefix+"receipt.json")).st_ino),receipt);
    EXPECT_EQ(static_cast<std::uint64_t>(DispatchRoot::info(root/"last-good-1-1.json").st_ino),good_inode);
    reopen();EXPECT_EQ(reserved_plans().recover(health.operation,planned_observation(health,health.sector,health.boot),true),done);
    EXPECT_EQ(reserved_plans().prepare(planned_health(health)),journal::Begin::already_recorded);
}
TEST_F(RaucHealthCapacity, NoEffectRecoveryAlsoConsumesTheOriginalOutcomeInode) {
    reserve();activate();bind();prepare();const auto inode=original(Role::outcome);
    const auto done=reserved_plans().recover(health.operation,planned_observation(health,health.before_sector,health.boot),true);
    EXPECT_EQ(done.at("phase"),"unchanged_observed");EXPECT_EQ(static_cast<std::uint64_t>(DispatchRoot::info(root/("healthy-"+health.operation+"-outcome.json")).st_ino),inode);
    EXPECT_TRUE(std::filesystem::exists(source(Role::receipt)));EXPECT_TRUE(std::filesystem::exists(source(Role::good)));
    reopen();EXPECT_EQ(reserved_plans().recover(health.operation,planned_observation(health,health.before_sector,health.boot),true),done);
}
TEST_F(RaucHealthCapacity, OriginalFilesAlreadyMovedToStagingRecoverWithoutAllocationOrReplacement) {
    reserve();activate();bind();ASSERT_EQ(reserved_plans().publish_intent(install::Json::parse(health.health_intent)),journal::Begin::published);
    const auto cut=[](auto step){if(step==journal::PublishStep::file_synced){throw std::runtime_error("before inode move");}};
    const auto move=[&](Role role,const std::string& name){const auto original_inode=original(role);
        ASSERT_EQ(::syscall(SYS_renameat2,resources.directory.get(),source(role).filename().c_str(),directory.get(),name.c_str(),RENAME_NOREPLACE),0);
        ASSERT_EQ(::fsync(directory.get()),0);ASSERT_EQ(::fsync(resources.directory.get()),0);
        EXPECT_EQ(static_cast<std::uint64_t>(DispatchRoot::info(root/name).st_ino),original_inode);reopen();
    };
    EXPECT_THROW(reserved_plans(cut).prepare(planned_health(health)),std::runtime_error);
    move(Role::plan,"health-plan-"+health.operation+".next");EXPECT_EQ(reserved_plans().prepare(planned_health(health)),journal::Begin::published);
    const auto receipt=install::Json::parse(health_plan::expected_receipt(health.health_intent));
    EXPECT_THROW(reserved_plans(cut).publish_receipt(receipt),std::runtime_error);
    move(Role::receipt,"healthy-"+health.operation+"-receipt.next");EXPECT_EQ(reserved_plans().publish_receipt(receipt),journal::Begin::published);
    {journal::Journal writer(directory.get(),lease.get(),journal::DisarmPolicy::required,::geteuid(),::getegid(),cut,journal::FallbackPolicy::reject,session.get());
        EXPECT_THROW(writer.record_good(1,health.boot,health.running,health.operation,health.nor),std::runtime_error);}
    const auto inode=original(Role::good);move(Role::good,"last-good-1-1.next");
    EXPECT_EQ(reserved_plans().recover(health.operation,planned_observation(health,health.sector,health.boot),true).at("phase"),"confirmed");
    EXPECT_EQ(static_cast<std::uint64_t>(DispatchRoot::info(root/"last-good-1-1.json").st_ino),inode);
}
TEST_F(RaucHealthCapacity, UsedSessionQuotaAndLostExtentCannotBeReplacedByLateAllocation) {
    reserve();activate();bind();const HealthFixture other(installed,Slot::b,3,5);
    EXPECT_THROW(bank->bind(install::Json::parse(other.health_intent)),std::runtime_error);
    ASSERT_EQ(reserved_plans().publish_intent(install::Json::parse(health.health_intent)),journal::Begin::published);
    journal::Fd file(::open(source(Role::receipt).c_str(),O_RDWR|O_CLOEXEC));ASSERT_GE(file.get(),0);
    const auto inode=original(Role::receipt);ASSERT_EQ(::ftruncate(file.get(),1),0);ASSERT_EQ(::ftruncate(file.get(),0),0);
    ASSERT_EQ(static_cast<std::uint64_t>(DispatchRoot::info(source(Role::receipt)).st_ino),inode);
    ASSERT_EQ(DispatchRoot::info(source(Role::receipt)).st_blocks,0);
    EXPECT_THROW(reserved_plans().prepare(planned_health(health)),std::runtime_error);
    EXPECT_FALSE(std::filesystem::exists(root/("health-plan-"+health.operation+".json")));EXPECT_EQ(DispatchRoot::info(source(Role::receipt)).st_blocks,0);
}
TEST_P(RaucHealthCapacityCut, FactoryCutsRecoverTheSameUnpublishedFilesWithoutReplacement) {
    EXPECT_THROW(Bank::reserve(guarded_owner(),resources.directory.get(),resources.lease.get(),1,[&](auto step){if(step==GetParam()){throw std::runtime_error("bank factory cut");}}),std::runtime_error);
    const auto inode=DispatchRoot::info(source(Role::binding)).st_ino;reserve();EXPECT_EQ(original(Role::binding),static_cast<std::uint64_t>(inode));
}
TEST_P(RaucHealthCapacityCut, BindingCutsReopenAndSealTheOriginalBindingBeforeIntent) {
    reserve();activate();const auto inode=original(Role::binding);
    EXPECT_THROW(bank->bind(install::Json::parse(health.health_intent),[&](auto step){if(step==GetParam()){throw std::runtime_error("binding cut");}}),std::runtime_error);
    bank.reset();bank=Bank::reopen(guarded_owner(),resources.directory.get(),resources.lease.get());bind();EXPECT_EQ(original(Role::binding),inode);
    EXPECT_FALSE(std::filesystem::exists(root/("healthy-"+health.operation+"-intent.json")));session->check_completion_capacity();
}
TEST_P(RaucHealthCapacityCut, PlanCutsFinishTheSameInodeAndExistingPlanNeverGrantsAgain) {
    reserve();activate();bind();ASSERT_EQ(reserved_plans().publish_intent(install::Json::parse(health.health_intent)),journal::Begin::published);const auto inode=original(Role::plan);
    EXPECT_THROW(reserved_plans([&](auto step){if(step==GetParam()){throw std::runtime_error("plan cut");}}).prepare(planned_health(health)),std::runtime_error);
    reopen();const auto begin=reserved_plans().prepare(planned_health(health));
    EXPECT_EQ(begin,GetParam()==journal::PublishStep::renamed||GetParam()==journal::PublishStep::directory_synced?journal::Begin::already_recorded:journal::Begin::published);
    EXPECT_EQ(static_cast<std::uint64_t>(DispatchRoot::info(root/("health-plan-"+health.operation+".json")).st_ino),inode);
    EXPECT_EQ(reserved_plans().prepare(planned_health(health)),journal::Begin::already_recorded);
}
TEST_P(RaucHealthCapacityCut, ProcessDeathDuringReceiptKeepsItsInodeAndCanFinishWithoutANewGrant) {
    reserve();activate();bind();prepare();const auto inode=original(Role::receipt);session.reset();bank.reset();const auto child=::fork();ASSERT_GE(child,0);
    if(child==0){try{reopen();(void)reserved_plans([&](auto step){if(step==GetParam()){::_exit(86);}})
        .publish_receipt(install::Json::parse(health_plan::expected_receipt(health.health_intent)));::_exit(91);}catch(...){::_exit(92);}}
    int status{};ASSERT_EQ(::waitpid(child,&status,0),child);ASSERT_TRUE(WIFEXITED(status));ASSERT_EQ(WEXITSTATUS(status),86);
    reopen();const auto done=reserved_plans().recover(health.operation,planned_observation(health,health.sector,health.boot),true);EXPECT_EQ(done.at("phase"),"confirmed");
    EXPECT_EQ(static_cast<std::uint64_t>(DispatchRoot::info(root/("healthy-"+health.operation+"-receipt.json")).st_ino),inode);
    EXPECT_EQ(reserved_plans().prepare(planned_health(health)),journal::Begin::already_recorded);
}
TEST_P(RaucHealthCapacityCut, LastGoodCutsRecoverOriginalProofAndKeepJournalBinding) {
    reserve();activate();bind();prepare();ASSERT_EQ(reserved_plans().publish_receipt(install::Json::parse(health_plan::expected_receipt(health.health_intent))),journal::Begin::published);
    const auto inode=original(Role::good);
    {journal::Journal owner(directory.get(),lease.get(),journal::DisarmPolicy::required,::geteuid(),::getegid(),
        [&](auto step){if(step==GetParam()){throw std::runtime_error("proof cut");}},journal::FallbackPolicy::reject,session.get());
        EXPECT_THROW(owner.record_good(1,health.boot,health.running,health.operation,health.nor),std::runtime_error);}
    reopen();
    EXPECT_EQ(reserved_plans().recover(health.operation,planned_observation(health,health.sector,health.boot),true).at("phase"),"confirmed");
    EXPECT_EQ(static_cast<std::uint64_t>(DispatchRoot::info(root/"last-good-1-1.json").st_ino),inode);
}
TEST_F(RaucHealthCapacity, MissingCompletionCapacityRejectsBeforePublishingThePlanWithoutFallback) {
    reserve();activate();bind();ASSERT_EQ(reserved_plans().publish_intent(install::Json::parse(health.health_intent)),journal::Begin::published);DispatchRoot retired;
    std::filesystem::rename(source(Role::receipt),retired.path/"original");
    EXPECT_THROW(reserved_plans().prepare(planned_health(health)),std::runtime_error);
    EXPECT_FALSE(std::filesystem::exists(source(Role::receipt)));EXPECT_FALSE(std::filesystem::exists(root/("health-plan-"+health.operation+".json")));
}
TEST_F(RaucHealthCapacity, CommittedSameBytesInAnotherInodeCannotBypassIdempotentPaths) {
    reserve();activate();bind();prepare();DispatchRoot retired;
    for(unsigned role=0;role<4;++role){if(role==2){(void)reserved_plans().recover(health.operation,planned_observation(health,health.sector,health.boot),true);}
        const auto target=role==0?root/("healthy-"+health.operation+"-intent.json"):role==1?root/("health-plan-"+health.operation+".json"):
        role==2?root/("healthy-"+health.operation+"-receipt.json"):root/"last-good-1-1.json";
        const auto bytes=sbk::edge::boot_effect_lab::read_file(target.c_str(),4096);std::filesystem::rename(target,retired.path/"original");DispatchRoot::write(target,bytes);
        if(role==0){EXPECT_THROW(reserved_plans().publish_intent(install::Json::parse(health.health_intent)),std::runtime_error);}
        else if(role==1){EXPECT_THROW(reserved_plans().prepare(planned_health(health)),std::runtime_error);}
        else{EXPECT_THROW(reserved_plans().recover(health.operation,planned_observation(health,health.sector,health.boot),true),std::runtime_error);}
        std::filesystem::remove(target);std::filesystem::rename(retired.path/"original",target);
    }
}
TEST_F(RaucHealthCapacity, BankRejectsQuotaForeignRootsAliasesAndMissingOriginalFiles) {
    EXPECT_THROW(Bank::reserve(guarded_owner(),resources.directory.get(),resources.lease.get(),0),std::runtime_error);
    EXPECT_THROW(Bank::reserve(guarded_owner(),resources.directory.get(),resources.lease.get(),Bank::max_sessions+1),std::runtime_error);
    EXPECT_THROW(Bank::reserve(guarded_owner(),directory.get(),lease.get(),1),std::runtime_error);reserve();const auto file=source(Role::receipt);DispatchRoot retired;bank.reset();
    for(unsigned fault=0;fault<5;++fault){
        if(fault==0){std::filesystem::rename(file,retired.path/"original");}
        else if(fault==1){std::filesystem::rename(file,retired.path/"original");DispatchRoot::write(file,"");}
        else if(fault==2){std::filesystem::create_hard_link(file,retired.path/"alias");}
        else if(fault==3){ASSERT_EQ(::chmod(file.c_str(),0644),0);}
        else{DispatchRoot::write(resources.path/"unknown","");}
        EXPECT_THROW(Bank::reopen(guarded_owner(),resources.directory.get(),resources.lease.get()),std::runtime_error)<<fault;
        if(fault<2){std::filesystem::remove(file);std::filesystem::rename(retired.path/"original",file);}
        else if(fault==2){std::filesystem::remove(retired.path/"alias");}else if(fault==3){ASSERT_EQ(::chmod(file.c_str(),0600),0);}else{std::filesystem::remove(resources.path/"unknown");}
    }
    bank=Bank::reopen(guarded_owner(),resources.directory.get(),resources.lease.get());EXPECT_EQ(bank->sessions(),1U);
}
TEST_F(RaucHealthCapacity, ASessionCannotBeBorrowedByAnotherJournalOrReboundToDifferentIntent) {
    reserve();activate();bind();DispatchRoot other;
    EXPECT_THROW((plan_store::Journal{other.directory.get(),other.lease.get(),::geteuid(),::getegid(),{},journal::FallbackPolicy::reject,session.get()}),std::runtime_error);
    auto changed=install::Json::parse(health.health_intent);changed["before"]=digest('e');ASSERT_TRUE(install::record::parse(changed.dump(),install::record::Kind::intent));
    EXPECT_ANY_THROW(bank->bind(changed));EXPECT_THROW(bank->find(std::string(32,'f')),std::runtime_error);
}
INSTANTIATE_TEST_SUITE_P(HealthCapacityBoundaries,RaucHealthCapacityCut,
    ::testing::Values(journal::PublishStep::created,journal::PublishStep::written,journal::PublishStep::file_synced,journal::PublishStep::renamed,journal::PublishStep::directory_synced));
install::NorStamp dispatch_booted_stamp(const ActivationFixture& fixture) {
    const slots::SlotRoles roles{fixture.installed.source};auto variables=slots::variables(fixture.after);variables[roles.target().counter]="0";
    return nor::activation_stamp(seal_state(variables),roles);
}
TEST_F(RaucInstallJournal, ReadOnlyReopenKeepsTheUnpublishedInodeAndNoEffectRecoveryDoesNotSend) {
    ActivationFixture fixture;fixture.intent.version=2;publish_installed(fixture);const auto owner=guarded_owner();
    ASSERT_EQ(owner.prepare_activation(fixture.intent,fixture.intent.before),journal::Begin::published);DispatchRoot capacity;
    auto reserved=owner.reserve_activation_dispatch(1,capacity.directory.get(),capacity.lease.get());const auto inode=reserved->file_inode();reserved.reset();
    const auto before=DispatchRoot::info(capacity.source(fixture.intent));
    auto reopened=owner.reopen_activation_dispatch(1,capacity.directory.get(),capacity.lease.get());
    EXPECT_EQ(reopened->file_inode(),inode);EXPECT_FALSE(reopened->published());EXPECT_FALSE(reopened->consumed());
    EXPECT_EQ(DispatchRoot::info(capacity.source(fixture.intent)).st_mtim.tv_nsec,before.st_mtim.tv_nsec);EXPECT_FALSE(owner.snapshot().staging);
    ASSERT_EQ(owner.prepare_activation_dispatch(1,reopened.get()),journal::Begin::published);
    auto stamp=fixture.intent.before;stamp.sector_sha256=digest('d');--stamp.source_attempts;
    EXPECT_EQ(owner.complete_activation(1,"15000000-0000-0000-0000-000000000000",fixture.intent.source,stamp,true,true,reopened.get()).outcome,activation::Readback::unchanged);
    EXPECT_TRUE(reopened->consumed());EXPECT_EQ(reopened->capacity_bytes(),0U);
    EXPECT_EQ(static_cast<std::uint64_t>(DispatchRoot::info(root/"activation-1-receipt.json").st_ino),inode);
}
TEST_P(RaucInstallJournalCut, DeathDuringReservedReceiptReopensOriginalCapacityAndNeverRegrants) {
    ActivationFixture fixture;fixture.intent.version=2;publish_installed(fixture);const auto owner=guarded_owner();
    ASSERT_EQ(owner.prepare_activation(fixture.intent,fixture.intent.before),journal::Begin::published);DispatchRoot capacity;
    auto reserved=owner.reserve_activation_dispatch(1,capacity.directory.get(),capacity.lease.get());const auto inode=reserved->file_inode();
    ASSERT_EQ(owner.prepare_activation_dispatch(1,reserved.get()),journal::Begin::published);reserved.reset();const auto child=::fork();ASSERT_GE(child,0);
    if(child==0){try{auto active=owner.reopen_activation_dispatch(1,capacity.directory.get(),capacity.lease.get());
        (void)guarded_owner([&](auto step){if(step==GetParam()){::_exit(86);}})
            .complete_activation(1,fixture.intent.boot,fixture.intent.source,fixture.intent.after,true,false,active.get());::_exit(91);
    }catch(...){::_exit(92);}}
    int status{};ASSERT_EQ(::waitpid(child,&status,0),child);ASSERT_TRUE(WIFEXITED(status));ASSERT_EQ(WEXITSTATUS(status),86);
    auto active=owner.reopen_activation_dispatch(1,capacity.directory.get(),capacity.lease.get());EXPECT_TRUE(active->published());EXPECT_EQ(active->file_inode(),inode);
    EXPECT_EQ(active->consumed(),GetParam()!=journal::PublishStep::created);
    if(owner.snapshot().staging){EXPECT_EQ(owner.prepare_activation_dispatch(1,active.get()),journal::Begin::already_recorded);}
    const auto recovered=owner.complete_activation(1,"15000000-0000-0000-0000-000000000000",fixture.installed.target,dispatch_booted_stamp(fixture),true,true,active.get());
    EXPECT_EQ(recovered.outcome,activation::Readback::activated);EXPECT_EQ(recovered.recovered,GetParam()==journal::PublishStep::created);
    EXPECT_EQ(recovered.boot,GetParam()==journal::PublishStep::created?"15000000-0000-0000-0000-000000000000":fixture.intent.boot);
    EXPECT_EQ(static_cast<std::uint64_t>(DispatchRoot::info(root/"activation-1-receipt.json").st_ino),inode);
    EXPECT_THROW(owner.reserve_activation_dispatch(1,capacity.directory.get(),capacity.lease.get()),std::runtime_error);
}
TEST_P(RaucInstallJournalCut, FinishingAnExistingReceiptAcrossRebootNeverRewritesHistoricalBytes) {
    ActivationFixture fixture;fixture.intent.version=2;publish_installed(fixture);const auto owner=guarded_owner();
    ASSERT_EQ(owner.prepare_activation(fixture.intent,fixture.intent.before),journal::Begin::published);DispatchRoot capacity;
    auto reserved=owner.reserve_activation_dispatch(1,capacity.directory.get(),capacity.lease.get());
    ASSERT_EQ(owner.prepare_activation_dispatch(1,reserved.get()),journal::Begin::published);
    EXPECT_THROW(guarded_owner([](auto step){if(step==journal::PublishStep::written){throw std::runtime_error("full receipt cut");}})
        .complete_activation(1,fixture.intent.boot,fixture.intent.source,fixture.intent.after,true,false,reserved.get()),std::runtime_error);
    const auto stage=root/"activation-1-receipt.next",target=root/"activation-1-receipt.json";
    const auto bytes=sbk::edge::boot_effect_lab::read_file(stage.c_str(),install::max_record_bytes);const auto original=DispatchRoot::info(stage);reserved.reset();
    auto reopened=owner.reopen_activation_dispatch(1,capacity.directory.get(),capacity.lease.get());EXPECT_TRUE(reopened->consumed());EXPECT_EQ(reopened->capacity_bytes(),0U);
    EXPECT_THROW(guarded_owner([&](auto step){if(step==GetParam()){throw std::runtime_error("finish cut");}})
        .complete_activation(1,"15000000-0000-0000-0000-000000000000",fixture.installed.target,dispatch_booted_stamp(fixture),true,true,reopened.get()),std::runtime_error);
    reopened.reset();reopened=owner.reopen_activation_dispatch(1,capacity.directory.get(),capacity.lease.get());
    const auto done=owner.complete_activation(1,"15000000-0000-0000-0000-000000000000",fixture.installed.target,dispatch_booted_stamp(fixture),true,true,reopened.get());
    EXPECT_FALSE(done.recovered);EXPECT_EQ(done.boot,fixture.intent.boot);EXPECT_EQ(sbk::edge::boot_effect_lab::read_file(target.c_str(),install::max_record_bytes),bytes);
    const auto final=DispatchRoot::info(target);EXPECT_EQ(final.st_ino,original.st_ino);EXPECT_EQ(final.st_mtim.tv_sec,original.st_mtim.tv_sec);EXPECT_EQ(final.st_mtim.tv_nsec,original.st_mtim.tv_nsec);
    EXPECT_THROW(owner.complete_activation(1,fixture.intent.boot,fixture.intent.source,fixture.intent.before,true,true,reopened.get()),std::runtime_error);
}
TEST_F(RaucInstallJournal, RecoveryRejectsMissingAliasedForeignAndLostExtentResourcesWithoutRepair) {
    ActivationFixture fixture;fixture.intent.version=2;publish_installed(fixture);const auto owner=guarded_owner();
    ASSERT_EQ(owner.prepare_activation(fixture.intent,fixture.intent.before),journal::Begin::published);DispatchRoot capacity,retired;
    auto reserved=owner.reserve_activation_dispatch(1,capacity.directory.get(),capacity.lease.get());
    ASSERT_EQ(owner.prepare_activation_dispatch(1,reserved.get()),journal::Begin::published);reserved.reset();
    const auto stage=root/"activation-1-receipt.next",manifest=capacity.manifest(fixture.intent);
    const auto ledger=sbk::edge::boot_effect_lab::read_file(manifest.c_str(),install::max_record_bytes);
    const auto marker=activation::dispatch_pending(activation::encode(fixture.intent));
    const auto restore=[&]{
        if(std::filesystem::exists(retired.path/"original")){std::filesystem::remove(stage);std::filesystem::rename(retired.path/"original",stage);}
        std::filesystem::remove(retired.path/"alias");std::filesystem::remove(capacity.source(fixture.intent));
        std::filesystem::remove(capacity.path/"unknown");std::filesystem::remove(capacity.path/("dispatch-"+fixture.intent.operation+".next"));
        DispatchRoot::write(manifest,ledger);DispatchRoot::write(stage,marker);
        journal::Fd file(::open(stage.c_str(),O_RDWR|O_CLOEXEC));ASSERT_GE(file.get(),0);ASSERT_EQ(::fallocate(file.get(),FALLOC_FL_KEEP_SIZE,0,4096),0);
    };
    for(unsigned fault=0;fault<8;++fault){SCOPED_TRACE(fault);
        if(fault==0){std::filesystem::remove(manifest);}
        else if(fault==1){std::filesystem::rename(stage,retired.path/"original");DispatchRoot::write(stage,marker);}
        else if(fault==2){DispatchRoot::write(capacity.source(fixture.intent),marker);}
        else if(fault==3){DispatchRoot::write(capacity.path/("dispatch-"+fixture.intent.operation+".next"),ledger);}
        else if(fault==4){DispatchRoot::write(capacity.path/"unknown","");}
        else if(fault==5){std::filesystem::rename(stage,retired.path/"original");}
        else if(fault==6){std::filesystem::create_hard_link(stage,retired.path/"alias");}
        else{DispatchRoot::write(stage,"");}
        const auto journal_count=std::distance(std::filesystem::directory_iterator(root),std::filesystem::directory_iterator{});
        const auto resource_count=std::distance(std::filesystem::directory_iterator(capacity.path),std::filesystem::directory_iterator{});
        EXPECT_THROW(owner.reopen_activation_dispatch(1,capacity.directory.get(),capacity.lease.get()),std::runtime_error);
        EXPECT_EQ(std::distance(std::filesystem::directory_iterator(root),std::filesystem::directory_iterator{}),journal_count);
        EXPECT_EQ(std::distance(std::filesystem::directory_iterator(capacity.path),std::filesystem::directory_iterator{}),resource_count);restore();
    }
    EXPECT_TRUE(owner.reopen_activation_dispatch(1,capacity.directory.get(),capacity.lease.get())->published());
}
TEST_F(RaucInstallJournal, RecoveryCanOverwritePartialReceiptOnlyWithTheOriginalRetainedExtentAndReadback) {
    ActivationFixture fixture;fixture.intent.version=2;publish_installed(fixture);const auto owner=guarded_owner();
    ASSERT_EQ(owner.prepare_activation(fixture.intent,fixture.intent.before),journal::Begin::published);DispatchRoot capacity;
    auto reserved=owner.reserve_activation_dispatch(1,capacity.directory.get(),capacity.lease.get());const auto inode=reserved->file_inode();
    ASSERT_EQ(owner.prepare_activation_dispatch(1,reserved.get()),journal::Begin::published);reserved.reset();
    {std::fstream output(root/"activation-1-receipt.next",std::ios::binary|std::ios::in|std::ios::out);ASSERT_TRUE(output);output<<"{\"partial\"";output.flush();ASSERT_TRUE(output);}
    auto active=owner.reopen_activation_dispatch(1,capacity.directory.get(),capacity.lease.get());EXPECT_FALSE(active->consumed());
    EXPECT_THROW(owner.complete_activation(1,fixture.intent.boot,fixture.intent.source,fixture.intent.after,false,false,active.get()),std::runtime_error);
    EXPECT_EQ(owner.complete_activation(1,fixture.intent.boot,fixture.intent.source,fixture.intent.after,true,false,active.get()).outcome,activation::Readback::activated);
    EXPECT_EQ(static_cast<std::uint64_t>(DispatchRoot::info(root/"activation-1-receipt.json").st_ino),inode);
}
TEST_F(RaucInstallJournal, RecoveryCannotBorrowAnotherJournalForIdenticalIntentAndWitnessBytes) {
    ActivationFixture fixture;fixture.intent.version=2;publish_installed(fixture);const auto owner=guarded_owner();
    ASSERT_EQ(owner.prepare_activation(fixture.intent,fixture.intent.before),journal::Begin::published);DispatchRoot capacity,other;
    auto reserved=owner.reserve_activation_dispatch(1,capacity.directory.get(),capacity.lease.get());
    ASSERT_EQ(owner.prepare_activation_dispatch(1,reserved.get()),journal::Begin::published);reserved.reset();
    for(const auto& file:std::filesystem::directory_iterator(root)){if(file.path().filename()!="owner.lock"){std::filesystem::copy_file(file.path(),other.path/file.path().filename());}}
    const journal::Journal wrong(other.directory.get(),other.lease.get(),journal::DisarmPolicy::required,::geteuid(),::getegid());
    EXPECT_THROW(wrong.reopen_activation_dispatch(1,capacity.directory.get(),capacity.lease.get()),std::runtime_error);
    EXPECT_TRUE(owner.reopen_activation_dispatch(1,capacity.directory.get(),capacity.lease.get())->published());
}
TEST_F(RaucInstallJournal, RequiredAndHalfSpecifiedRecoveryRootsFailBeforeNativeLabOrDeviceAccess) {
    for(unsigned fault=0;fault<3;++fault){activation_guard::ConfigGateOptions options;options.required=fault==0;
        if(fault==1){options.dispatch_directory=directory.get();}if(fault==2){options.dispatch_lease=lease.get();}
        try{activation_guard::inspect_boot(directory.get(),lease.get(),{},options);FAIL()<<"missing dispatch root admitted";}
        catch(const std::runtime_error& error){EXPECT_STREQ(error.what(),"COW recovery dispatch root required");}
    }
}
TEST_F(RaucInstallJournal, ReservedWitnessMovesTheOriginalInodeAndKeepsExtentAtReceiptCreatedBoundary) {
    ActivationFixture fixture;fixture.intent.version=2;publish_installed(fixture);const auto owner=guarded_owner();
    ASSERT_EQ(owner.prepare_activation(fixture.intent,fixture.intent.before),journal::Begin::published);DispatchRoot capacity;
    auto reserved=owner.reserve_activation_dispatch(1,capacity.directory.get(),capacity.lease.get());const auto original=DispatchRoot::info(capacity.source(fixture.intent));
    EXPECT_EQ(static_cast<std::uint64_t>(original.st_ino),reserved->file_inode());EXPECT_GE(static_cast<std::uint64_t>(original.st_blocks)*512U,reserved->capacity_bytes());
    EXPECT_EQ(sbk::edge::boot_effect_lab::read_file(capacity.source(fixture.intent).c_str(),install::max_record_bytes),activation::dispatch_pending(activation::encode(fixture.intent)));
    ASSERT_EQ(owner.prepare_activation_dispatch(1,reserved.get()),journal::Begin::published);EXPECT_TRUE(reserved->published());EXPECT_FALSE(std::filesystem::exists(capacity.source(fixture.intent)));
    const auto stage=root/"activation-1-receipt.next";EXPECT_EQ(DispatchRoot::info(stage).st_ino,original.st_ino);
    EXPECT_EQ(sbk::edge::boot_effect_lab::read_file(stage.c_str(),install::max_record_bytes),activation::dispatch_pending(activation::encode(fixture.intent)));
    bool checked=false;const auto result=guarded_owner([&](auto step){if(step==journal::PublishStep::created){checked=true;
        EXPECT_GE(static_cast<std::uint64_t>(DispatchRoot::info(stage).st_blocks)*512U,reserved->capacity_bytes());}})
        .complete_activation(1,fixture.intent.boot,fixture.intent.source,fixture.intent.after,true,false,reserved.get());
    EXPECT_TRUE(checked);EXPECT_EQ(result.outcome,activation::Readback::activated);EXPECT_EQ(DispatchRoot::info(root/"activation-1-receipt.json").st_ino,original.st_ino);
    EXPECT_EQ(owner.complete_activation(1,fixture.intent.boot,fixture.intent.source,fixture.intent.after,true,false,reserved.get()),result);
}
TEST_F(RaucInstallJournal, ReplacingTheSourceAfterSyncCannotMoveAForeignInodeIntoTheWitness) {
    ActivationFixture fixture;fixture.intent.version=2;publish_installed(fixture);const auto owner=guarded_owner();
    ASSERT_EQ(owner.prepare_activation(fixture.intent,fixture.intent.before),journal::Begin::published);DispatchRoot capacity,retired;
    auto reserved=owner.reserve_activation_dispatch(1,capacity.directory.get(),capacity.lease.get());bool replaced=false;
    EXPECT_THROW(guarded_owner([&](auto step){if(step==journal::PublishStep::file_synced){replaced=true;
        std::filesystem::rename(capacity.source(fixture.intent),retired.path/"original");
        DispatchRoot::write(capacity.source(fixture.intent),activation::dispatch_pending(activation::encode(fixture.intent)));}})
        .prepare_activation_dispatch(1,reserved.get()),std::runtime_error);
    EXPECT_TRUE(replaced);EXPECT_FALSE(reserved->published());EXPECT_FALSE(owner.snapshot().staging);
    EXPECT_NE(static_cast<std::uint64_t>(DispatchRoot::info(capacity.source(fixture.intent)).st_ino),reserved->file_inode());
}
TEST_F(RaucInstallJournal, ReplacingAReceiptStageAfterSyncCannotCommitAForeignInode) {
    ActivationFixture fixture;fixture.intent.version=2;publish_installed(fixture);const auto owner=guarded_owner();
    ASSERT_EQ(owner.prepare_activation(fixture.intent,fixture.intent.before),journal::Begin::published);DispatchRoot capacity,retired;
    auto reserved=owner.reserve_activation_dispatch(1,capacity.directory.get(),capacity.lease.get());
    ASSERT_EQ(owner.prepare_activation_dispatch(1,reserved.get()),journal::Begin::published);const auto stage=root/"activation-1-receipt.next";bool replaced=false;
    EXPECT_THROW(guarded_owner([&](auto step){if(step==journal::PublishStep::file_synced){replaced=true;
        const auto bytes=sbk::edge::boot_effect_lab::read_file(stage.c_str(),install::max_record_bytes);
        std::filesystem::rename(stage,retired.path/"original");DispatchRoot::write(stage,bytes);}})
        .complete_activation(1,fixture.intent.boot,fixture.intent.source,fixture.intent.after,true,false,reserved.get()),std::runtime_error);
    EXPECT_TRUE(replaced);EXPECT_FALSE(std::filesystem::exists(root/"activation-1-receipt.json"));
    EXPECT_THROW(owner.complete_activation(1,fixture.intent.boot,fixture.intent.source,fixture.intent.after,true,true,reserved.get()),std::runtime_error);
}
TEST_P(RaucInstallJournalCut, DispatchResourceFactoryCutsRecoverTheSameUnpublishedInode) {
    ActivationFixture fixture;fixture.intent.version=2;publish_installed(fixture);const auto owner=guarded_owner();
    ASSERT_EQ(owner.prepare_activation(fixture.intent,fixture.intent.before),journal::Begin::published);DispatchRoot capacity;
    EXPECT_THROW(owner.reserve_activation_dispatch(1,capacity.directory.get(),capacity.lease.get(),[&](auto step){if(step==GetParam()){throw std::runtime_error("resource cut");}}),std::runtime_error);
    const auto before=DispatchRoot::info(capacity.source(fixture.intent));EXPECT_FALSE(owner.snapshot().staging);
    auto resumed=owner.reserve_activation_dispatch(1,capacity.directory.get(),capacity.lease.get());EXPECT_EQ(resumed->file_inode(),static_cast<std::uint64_t>(before.st_ino));
    ASSERT_EQ(owner.prepare_activation_dispatch(1,resumed.get()),journal::Begin::published);EXPECT_EQ(DispatchRoot::info(root/"activation-1-receipt.next").st_ino,before.st_ino);
}
TEST_P(RaucInstallJournalCut, ReservedDispatchCutsRetainCapacityAndNeverRegrantAnExistingWitness) {
    ActivationFixture fixture;fixture.intent.version=2;publish_installed(fixture);const auto owner=guarded_owner();
    ASSERT_EQ(owner.prepare_activation(fixture.intent,fixture.intent.before),journal::Begin::published);DispatchRoot capacity;
    auto reserved=owner.reserve_activation_dispatch(1,capacity.directory.get(),capacity.lease.get());const auto inode=reserved->file_inode();
    EXPECT_THROW(guarded_owner([&](auto step){if(step==GetParam()){throw std::runtime_error("witness cut");}}).prepare_activation_dispatch(1,reserved.get()),std::runtime_error);
    const bool moved=GetParam()==journal::PublishStep::renamed||GetParam()==journal::PublishStep::directory_synced;
    EXPECT_EQ(std::filesystem::exists(root/"activation-1-receipt.next"),moved);reserved.reset();
    if(moved){EXPECT_THROW(owner.reserve_activation_dispatch(1,capacity.directory.get(),capacity.lease.get()),std::runtime_error);
        EXPECT_EQ(owner.prepare_activation_dispatch(1),journal::Begin::already_recorded);}
    else{auto retry=owner.reserve_activation_dispatch(1,capacity.directory.get(),capacity.lease.get());EXPECT_EQ(retry->file_inode(),inode);
        ASSERT_EQ(owner.prepare_activation_dispatch(1,retry.get()),journal::Begin::published);}
    EXPECT_EQ(static_cast<std::uint64_t>(DispatchRoot::info(root/"activation-1-receipt.next").st_ino),inode);
    EXPECT_EQ(owner.complete_activation(1,fixture.intent.boot,fixture.intent.source,fixture.intent.before,true,true).outcome,activation::Readback::unchanged);
}
TEST_P(RaucInstallJournalCut, ProcessDeathDuringReservedDispatchUsesActualNamespaceInsteadOfAck) {
    ActivationFixture fixture;fixture.intent.version=2;publish_installed(fixture);const auto owner=guarded_owner();
    ASSERT_EQ(owner.prepare_activation(fixture.intent,fixture.intent.before),journal::Begin::published);DispatchRoot capacity;
    const auto child=::fork();ASSERT_GE(child,0);
    if(child==0){try{auto reserved=owner.reserve_activation_dispatch(1,capacity.directory.get(),capacity.lease.get());
        (void)guarded_owner([&](auto step){if(step==GetParam()){::_exit(86);}}).prepare_activation_dispatch(1,reserved.get());::_exit(91);}catch(...){::_exit(92);}}
    int status{};ASSERT_EQ(::waitpid(child,&status,0),child);ASSERT_TRUE(WIFEXITED(status));ASSERT_EQ(WEXITSTATUS(status),86);
    if(!owner.snapshot().staging){auto resumed=owner.reserve_activation_dispatch(1,capacity.directory.get(),capacity.lease.get());
        ASSERT_EQ(owner.prepare_activation_dispatch(1,resumed.get()),journal::Begin::published);}
    else{EXPECT_EQ(owner.prepare_activation_dispatch(1),journal::Begin::already_recorded);}
    EXPECT_EQ(owner.complete_activation(1,fixture.intent.boot,fixture.intent.source,fixture.intent.after,true,true).outcome,activation::Readback::activated);
}
TEST_F(RaucInstallJournal, DispatchCapacityCannotBorrowAnotherJournalEvenForIdenticalIntentBytes) {
    ActivationFixture fixture;fixture.intent.version=2;publish_installed(fixture);const auto owner=guarded_owner();
    ASSERT_EQ(owner.prepare_activation(fixture.intent,fixture.intent.before),journal::Begin::published);DispatchRoot capacity,other;
    auto reserved=owner.reserve_activation_dispatch(1,capacity.directory.get(),capacity.lease.get());
    for(const auto& file:std::filesystem::directory_iterator(root)){if(file.path().filename()!="owner.lock"){std::filesystem::copy_file(file.path(),other.path/file.path().filename());}}
    const journal::Journal wrong(other.directory.get(),other.lease.get(),journal::DisarmPolicy::required,::geteuid(),::getegid());
    EXPECT_THROW(wrong.prepare_activation_dispatch(1,reserved.get()),std::runtime_error);EXPECT_FALSE(wrong.snapshot().staging);EXPECT_FALSE(reserved->published());
    EXPECT_EQ(owner.prepare_activation_dispatch(1,reserved.get()),journal::Begin::published);
}
TEST_F(RaucInstallJournal, PreparedDispatchRechecksPrivateManifestAndMarkerBeforeMovingAnInode) {
    ActivationFixture fixture;fixture.intent.version=2;publish_installed(fixture);const auto owner=guarded_owner();
    ASSERT_EQ(owner.prepare_activation(fixture.intent,fixture.intent.before),journal::Begin::published);
    for(const bool manifest:{false,true}){DispatchRoot capacity;auto reserved=owner.reserve_activation_dispatch(1,capacity.directory.get(),capacity.lease.get());
        DispatchRoot::write(manifest?capacity.manifest(fixture.intent):capacity.source(fixture.intent),"foreign");
        EXPECT_THROW(owner.prepare_activation_dispatch(1,reserved.get()),std::runtime_error);EXPECT_FALSE(reserved->published());
        EXPECT_FALSE(owner.snapshot().staging);EXPECT_TRUE(std::filesystem::exists(capacity.source(fixture.intent)));
    }
}
TEST_F(RaucInstallJournal, ResourceMissingAliasForeignManifestAndUnknownNamesNeverMintReplacementCapacity) {
    ActivationFixture fixture;fixture.intent.version=2;publish_installed(fixture);const auto owner=guarded_owner();
    ASSERT_EQ(owner.prepare_activation(fixture.intent,fixture.intent.before),journal::Begin::published);
    for(unsigned fault=0;fault<7;++fault){DispatchRoot capacity,retired;
        auto reserved=owner.reserve_activation_dispatch(1,capacity.directory.get(),capacity.lease.get());reserved.reset();const auto file=capacity.source(fixture.intent);
        if(fault==0){std::filesystem::remove(file);}
        else if(fault==1){std::filesystem::rename(file,retired.path/"old");DispatchRoot::write(file,"");}
        else if(fault==2){auto value=install::Json::parse(sbk::edge::boot_effect_lab::read_file(capacity.manifest(fixture.intent).c_str(),4096));
            value["intent_sha256"]=std::string(64,'f');DispatchRoot::write(capacity.manifest(fixture.intent),value.dump()+'\n');}
        else if(fault==3){ASSERT_EQ(::chmod(file.c_str(),0644),0);}
        else if(fault==4){std::filesystem::create_hard_link(file,retired.path/"alias");}
        else if(fault==5){DispatchRoot::write(file,"foreign payload");}
        else{DispatchRoot::write(capacity.path/"unknown","");}
        EXPECT_THROW(owner.reserve_activation_dispatch(1,capacity.directory.get(),capacity.lease.get()),std::runtime_error)<<fault;
        EXPECT_FALSE(owner.snapshot().staging);if(fault==0){EXPECT_FALSE(std::filesystem::exists(file));}
        if(fault==3){EXPECT_EQ(DispatchRoot::info(file).st_mode&07777U,0644U);}
    }
}
TEST_F(RaucInstallJournal, ResourceRootMustBeDistinctLeasedAndBounded) {
    ActivationFixture fixture;fixture.intent.version=2;publish_installed(fixture);const auto owner=guarded_owner();
    ASSERT_EQ(owner.prepare_activation(fixture.intent,fixture.intent.before),journal::Begin::published);DispatchRoot capacity;
    EXPECT_THROW(owner.reserve_activation_dispatch(1,directory.get(),lease.get()),std::runtime_error);
    journal::Fd second(::openat(capacity.directory.get(),"owner.lock",O_RDWR|O_NOFOLLOW|O_CLOEXEC));
    EXPECT_THROW(owner.reserve_activation_dispatch(1,capacity.directory.get(),second.get()),std::runtime_error);
    for(unsigned i=0;i<journal::Journal::dispatch_capacity_limit;++i){
        const auto operation=std::string(31,'a')+static_cast<char>('0'+i);DispatchRoot::write(capacity.path/("dispatch-"+operation+".reserve"),"");}
    EXPECT_THROW(owner.reserve_activation_dispatch(1,capacity.directory.get(),capacity.lease.get()),std::runtime_error);EXPECT_FALSE(std::filesystem::exists(capacity.source(fixture.intent)));
}

TEST_P(RaucInstallJournalCut, IntentCanOnlyGrantOnceAfterEveryPublishBoundary) {
    const auto intent = intent_for();
    const auto preimage = observe(intent, intent.target_before_sha256);
    const auto cut = [this](journal::PublishStep step) {
        if (step == GetParam()) { throw std::runtime_error("simulated interruption"); }
    };
    EXPECT_ANY_THROW(owner(cut).prepare(intent, preimage));
    open_lease();
    const auto published = GetParam() == journal::PublishStep::renamed || GetParam() == journal::PublishStep::directory_synced;
    EXPECT_EQ(owner().latest().has_value(), published);
    EXPECT_EQ(owner().prepare(intent, preimage), published ? journal::Begin::already_recorded : journal::Begin::published);
    EXPECT_EQ(owner().prepare(intent, preimage), journal::Begin::already_recorded);
    EXPECT_FALSE(std::filesystem::exists(root / "install-1-intent.next"));
}

TEST_P(RaucInstallJournalCut, ReceiptCanBeAuditedOrRecoveredAfterNewBoot) {
    const auto intent = intent_for(Slot::b);
    ASSERT_EQ(owner().prepare(intent, observe(intent, intent.target_before_sha256)), journal::Begin::published);
    auto measured = observe(intent, intent.candidate_sha256);
    const auto cut = [this](journal::PublishStep step) {
        if (step == GetParam()) { throw std::runtime_error("simulated interruption"); }
    };
    EXPECT_ANY_THROW(owner(cut).complete(1, measured, true, false));
    open_lease();
    const auto state = owner().latest();
    ASSERT_TRUE(state);
    const bool published = GetParam() == journal::PublishStep::renamed || GetParam() == journal::PublishStep::directory_synced;
    EXPECT_EQ(state->receipt.has_value(), published);
    if (published) {
        ASSERT_TRUE(state->receipt);
        EXPECT_TRUE(install::matches(state->bytes, *state->receipt));
    } else {
        measured.boot = "13000000-0000-0000-0000-000000000000";
        measured.nor.sector_sha256 = digest('b');
        --measured.nor.source_attempts;
        const auto recovered = owner().complete(1, measured, true, true);
        EXPECT_TRUE(recovered.recovered);
        EXPECT_EQ(recovered.outcome, Readback::installed);
    }
    EXPECT_FALSE(std::filesystem::exists(root / "install-1-receipt.next"));
}

INSTANTIATE_TEST_SUITE_P(PublishBoundaries, RaucInstallJournalCut,
    ::testing::Values(journal::PublishStep::created, journal::PublishStep::written, journal::PublishStep::file_synced,
                      journal::PublishStep::renamed, journal::PublishStep::directory_synced));

namespace mapped=sbk::edge::rauc_journal_slots;
class MappedRecordIo:public sbk::edge::platform::linux::LinuxFileIo {
public:
    bool fail_sync{};
    bool partial_write{},fail_sync_after_write{},fail_close_after_write{},wrote{};
    std::size_t reads{};
    int sync(int fd) override{if(fail_sync||(fail_sync_after_write&&wrote)){errno=EIO;return -1;}return LinuxFileIo::sync(fd);}
    std::ptrdiff_t read(int fd,char* data,std::size_t bytes) override{++reads;return LinuxFileIo::read(fd,data,bytes);}
    std::ptrdiff_t write(int fd,const char* data,std::size_t bytes) override{
        if(partial_write&&wrote){errno=EIO;return -1;}
        const auto result=LinuxFileIo::write(fd,data,partial_write?std::min<std::size_t>(bytes,17):bytes);
        if(result>0){wrote=true;}return result;
    }
    int close(int fd) override{
        const auto result=LinuxFileIo::close(fd);
        if(fail_close_after_write&&wrote){fail_close_after_write=false;errno=EIO;return -1;}return result;
    }
};
class RaucMappedJournal:public RaucInstallJournal {
protected:
    file_test::TempRoot record_root;
    ActivationFixture fixture;
    std::shared_ptr<MappedRecordIo> record_io=std::make_shared<MappedRecordIo>();
    std::unique_ptr<sbk::edge::update::RootJobRecordStore> store;
    std::shared_ptr<sbk::edge::update::RootJobRecordSession> session;
    std::unique_ptr<mapped::Publisher> publisher;
    sbk::edge::update::RootJobRecordRequest request;
    mapped::Publisher::Profile profile=mapped::Publisher::Profile::immutable_records;
    void make(std::size_t count=32,bool initialize=true,mapped::Publisher::Profile selected=mapped::Publisher::Profile::immutable_records){
        using namespace sbk::edge;
        profile=selected;
        auto files=platform::linux::open_durable_files(record_root.path,record_io);ASSERT_TRUE(files.ok());
        store=std::make_unique<update::RootJobRecordStore>(std::move(files.files));
        request=mapped::Publisher::request({std::string(32,'2'),std::string(32,'3'),fixture.installed.job,"A","B",
            fixture.installed.release_sha256,std::string(32,'4'),1,2},count,profile);
        const auto opened=store->create(request);ASSERT_TRUE(opened.ok());session=opened.session;
        publisher=std::make_unique<mapped::Publisher>(session,directory.get(),lease.get(),fixture.installed,initialize,::geteuid(),::getegid(),profile);
    }
    journal::Journal mapped_owner(){return {directory.get(),lease.get(),journal::DisarmPolicy::required,::geteuid(),::getegid(),{},journal::FallbackPolicy::supported,publisher.get()};}
    plan_store::Journal mapped_plans(){return {directory.get(),lease.get(),::geteuid(),::getegid(),{},journal::FallbackPolicy::supported,publisher.get()};}
    void installed(){
        const auto owner=mapped_owner();const auto value=disarm::bind(fixture.installed,std::string(32,'c'),digest('e'),fixture.installed.nor_before);
        ASSERT_EQ(owner.prepare_disarm(value,value.before),journal::DisarmBegin::already_disabled);
        (void)owner.complete_disarm(1,value.boot,value.source,value.after,true,false);
        ASSERT_EQ(owner.prepare(fixture.installed,observe(fixture.installed,fixture.installed.target_before_sha256)),journal::Begin::published);
        (void)owner.complete(1,observe(fixture.installed,fixture.installed.candidate_sha256),true,false);
    }
    void active(){installed();const auto owner=mapped_owner();
        ASSERT_EQ(owner.prepare_activation(fixture.intent,fixture.intent.before),journal::Begin::published);
        (void)owner.complete_activation(1,fixture.intent.boot,fixture.installed.source,fixture.intent.after,true,false);
    }
    journal::LastGoodEntry confirm(const HealthFixture& health){
        auto plans=mapped_plans();const auto intent=install::Json::parse(health.health_intent);
        (void)plans.publish_intent(intent);
        (void)plans.prepare_native(intent,nor::health_preimage_stamp(health.before_sector,{health.running}),health.nor,health.running);
        (void)plans.publish_receipt(install::Json::parse(health_plan::expected_receipt(health.health_intent)));
        return mapped_owner().record_good(1,health.boot,health.running,health.operation,health.nor);
    }
    void restart(){
        publisher.reset();store.reset();auto files=sbk::edge::platform::linux::open_durable_files(record_root.path);ASSERT_TRUE(files.ok());
        store=std::make_unique<sbk::edge::update::RootJobRecordStore>(std::move(files.files));
        auto opened=store->open(request);ASSERT_TRUE(opened.ok());session=opened.session;
        publisher=std::make_unique<mapped::Publisher>(session,directory.get(),lease.get(),fixture.installed,false,::geteuid(),::getegid(),profile);
    }
    void retry_with_failed_confirmation(unsigned which){
        make();if(which>=4){active();}else{installed();}auto owner=mapped_owner();
        record_io->fail_sync=true;
        auto retry=[&]{
            const auto value=disarm::bind(fixture.installed,std::string(32,'c'),digest('e'),fixture.installed.nor_before);
            switch(which){
            case 0:(void)owner.prepare(fixture.installed,observe(fixture.installed,fixture.installed.target_before_sha256));break;
            case 1:(void)owner.complete(1,observe(fixture.installed,fixture.installed.candidate_sha256),true,false);break;
            case 2:(void)owner.prepare_disarm(value,value.before);break;
            case 3:(void)owner.complete_disarm(1,value.boot,value.source,value.after,true,false);break;
            case 4:(void)owner.prepare_activation(fixture.intent,fixture.intent.before);break;
            case 5:(void)owner.complete_activation(1,fixture.intent.boot,fixture.installed.source,fixture.intent.after,true,false);break;
            default:throw std::logic_error("invalid retry fixture");
            }
        };
        EXPECT_THROW(retry(),std::runtime_error);EXPECT_FALSE(session->valid());
    }
};
TEST_F(RaucMappedJournal, NativeInstallActivationHealthAndGoodReopenWithoutCreatingJournalNames){
    make();active();HealthFixture health(fixture,Slot::b,2,5);
    {auto plans=mapped_plans();const auto intent=install::Json::parse(health.health_intent);
    EXPECT_EQ(plans.publish_intent(intent),journal::Begin::published);
    EXPECT_EQ(plans.publish_intent(intent),journal::Begin::already_recorded);
    EXPECT_EQ(plans.prepare(planned_health(health)),journal::Begin::published);
    EXPECT_EQ(plans.prepare(planned_health(health)),journal::Begin::already_recorded);
    EXPECT_EQ(plans.publish_receipt(install::Json::parse(health_plan::expected_receipt(health.health_intent))),journal::Begin::published);}
    const auto proof=mapped_owner().record_good(1,health.boot,health.running,health.operation,health.nor);
    EXPECT_EQ(mapped_owner().record_good(1,health.boot,health.running,health.operation,health.nor).bytes,proof.bytes);
    const auto view=inventory::capture(directory.get(),lease.get(),{},::geteuid(),::getegid(),inventory::FormatSet::fallback_install,publisher.get());
    ASSERT_TRUE(view.install);EXPECT_FALSE(view.install->pending);EXPECT_EQ(view.entries,11U);
    EXPECT_EQ(std::distance(std::filesystem::directory_iterator(root),std::filesystem::directory_iterator{}),1);
    restart();ASSERT_TRUE(mapped_owner().latest_good());EXPECT_EQ(mapped_owner().latest_good()->bytes,proof.bytes);
    EXPECT_TRUE(mapped_plans().receipt(health.operation));EXPECT_TRUE(mapped_plans().load(health.operation));
}
TEST_F(RaucMappedJournal, ExistingNativeFilesRemainReadableWithMappedHealth){
    publish_installed(fixture);make();EXPECT_TRUE(mapped_owner().latest()->receipt);
    EXPECT_EQ(mapped_owner().prepare_activation(fixture.intent,fixture.intent.before),journal::Begin::published);
    EXPECT_EQ(publisher->logical_records().size(),1U);EXPECT_TRUE(std::filesystem::exists(root/"install-1-intent.json"));
    restart();EXPECT_TRUE(mapped_owner().latest_activation());
}
TEST_F(RaucMappedJournal, DuplicatePhysicalRecordFailsEvenWithIdenticalBytes){
    make();installed();const auto bytes=publisher->logical_records().at("install-1-intent.json");put("install-1-intent.json",bytes);
    EXPECT_THROW(mapped_owner().snapshot(),std::runtime_error);
    EXPECT_THROW(inventory::capture(directory.get(),lease.get(),{},::geteuid(),::getegid(),inventory::FormatSet::fallback_install,publisher.get()),std::runtime_error);
}
TEST_F(RaucMappedJournal, WrongScopeUnknownRecordAndProtocol2AreDeniedBeforeWrite){
    make();installed();auto wrong=fixture.installed;wrong.job=std::string(32,'f');
    const auto before=publisher->logical_records();
    EXPECT_THROW(publisher->publish("install-1-intent.json",install::encode_intent(wrong),{},{}),std::runtime_error);
    EXPECT_THROW(publisher->publish("unknown.json","{}",{},{}),std::runtime_error);
    auto v2=fixture.intent;v2.version=2;EXPECT_THROW(mapped_owner().prepare_activation(v2,v2.before),std::runtime_error);
    EXPECT_THROW(mapped_owner().reserve_activation_dispatch(1,directory.get(),lease.get()),std::runtime_error);
    EXPECT_THROW(mapped_owner().reopen_activation_dispatch(1,directory.get(),lease.get()),std::runtime_error);
    EXPECT_THROW(mapped_owner().prepare_activation_dispatch(1),std::runtime_error);
    EXPECT_EQ(publisher->logical_records(),before);EXPECT_FALSE(std::filesystem::exists(root/"activation-1-receipt.next"));
}
TEST_F(RaucMappedJournal, ForeignJournalCannotBeRebound){
    make();file_test::TempRoot other;const journal::Fd other_directory(::open(other.path.c_str(),O_RDONLY|O_DIRECTORY|O_CLOEXEC));
    ASSERT_GE(other_directory.get(),0);EXPECT_THROW(publisher->check_owner(other_directory.get(),lease.get(),::geteuid(),::getegid()),std::runtime_error);
}
TEST_F(RaucMappedJournal, ReopenDoesNotInitializeMissingBinding){
    EXPECT_THROW(make(32,false),std::runtime_error);ASSERT_TRUE(session);
    EXPECT_EQ(session->read("journal-binding").state,sbk::edge::update::RootJobRecordState::unused_bytes);
}
TEST_F(RaucMappedJournal, MalformedInnerRecordCannotBecomeAbsence){
    make();ASSERT_TRUE(session->put("journal000","broken").ok());
    EXPECT_THROW(mapped_owner().snapshot(),std::runtime_error);
    EXPECT_THROW(publisher->check_completion_capacity(),std::runtime_error);
    EXPECT_THROW(restart(),std::runtime_error);
}
TEST_F(RaucMappedJournal, CompletionChecksActualUnusedSlotsAndStopRevokes){
    make(6);EXPECT_NO_THROW(publisher->check_completion_capacity());installed();
    EXPECT_THROW(publisher->check_completion_capacity(),std::runtime_error);store->stop();
    EXPECT_THROW(mapped_owner().snapshot(),std::runtime_error);
    EXPECT_THROW(publisher->logical_records(),std::runtime_error);
}
TEST_F(RaucMappedJournal, FallbackObservationAndNextHealthRevisionUseMappedRecords){
    FallbackFixture health;health.confirmed.health_receipt=health_plan::expected_receipt(health.confirmed.health_intent);
    health.previous_good=good::encode(good::make(health.confirmed.evidence(),health.confirmed.running,health.confirmed.nor,1,""));
    make();active();EXPECT_EQ(confirm(health.confirmed).bytes,health.previous_good);
    const auto observation=health.observation();ASSERT_TRUE(observation);
    {fallback_store::Journal observations(directory.get(),lease.get(),::geteuid(),::getegid(),{},publisher.get());
    EXPECT_EQ(observations.publish(*observation),journal::Begin::published);
    EXPECT_EQ(observations.publish(*observation),journal::Begin::already_recorded);
    EXPECT_EQ(observations.lookup(1,health.recovered.boot),observation);EXPECT_TRUE(mapped_owner().snapshot().fallback_pending);}
    const auto proof=confirm(health.recovered);EXPECT_EQ(proof.value.revision,2U);EXPECT_FALSE(mapped_owner().snapshot().fallback_pending);
    restart();EXPECT_EQ(mapped_owner().latest_good()->bytes,proof.bytes);
}
TEST_F(RaucMappedJournal, NoEffectHealthOutcomeIsReadableAndSurvivesReopen){
    make();active();HealthFixture health(fixture,Slot::b,2,5);{auto plans=mapped_plans();
    (void)plans.publish_intent(install::Json::parse(health.health_intent));(void)plans.prepare(planned_health(health));
    const auto actual=planned_observation(health,health.before_sector,health.boot);
    EXPECT_EQ(plans.recover(health.operation,actual,true).at("phase"),"unchanged_observed");
    ASSERT_TRUE(plans.outcome(health.operation));EXPECT_FALSE(plans.receipt(health.operation));}
    restart();EXPECT_TRUE(mapped_plans().outcome(health.operation));EXPECT_FALSE(mapped_owner().latest_good());
}
TEST_F(RaucMappedJournal, LegacyStageIsRetainedUntilExplicitCancellation){
    const auto value=disarm::bind(fixture.installed,std::string(32,'c'),digest('e'),fixture.installed.nor_before);
    const auto prefix=disarm::encode(value).substr(0,80);put("disarm-1-intent.next",prefix);make();
    EXPECT_THROW(mapped_owner().prepare_disarm(value,value.before),std::runtime_error);
    EXPECT_EQ(file_test::get(root/"disarm-1-intent.next"),prefix);EXPECT_TRUE(publisher->logical_records().empty());
}
TEST_F(RaucMappedJournal, ForeignDisarmScopeCannotConsumeAnySlot){
    make();auto foreign=fixture.installed;foreign.release_sha256=digest('f');
    const auto value=disarm::bind(foreign,std::string(32,'c'),digest('e'),foreign.nor_before);
    EXPECT_THROW(publisher->publish("disarm-1-intent.json",disarm::encode(value),{},{}),std::runtime_error);
    EXPECT_TRUE(publisher->logical_records().empty());EXPECT_TRUE(session->check().ok());
}
TEST_F(RaucMappedJournal, AHistorySnapshotDoesNotRereadTheWholePoolForEveryReference){
    make();active();HealthFixture health(fixture,Slot::b,2,5);(void)confirm(health);
    auto before=record_io->reads;(void)publisher->logical_records();const auto one_capture=record_io->reads-before;
    before=record_io->reads;const auto snapshot=mapped_owner().snapshot();const auto snapshot_reads=record_io->reads-before;
    ASSERT_TRUE(snapshot.latest_good);EXPECT_GT(one_capture,0U);EXPECT_LE(snapshot_reads,one_capture+4);
}
TEST_F(RaucMappedJournal, DuplicateInnerAndLegacyNamesFailWithoutDirectoryMutation){
    publish_installed(fixture);make();const std::string name="install-1-intent.json";
    std::string payload(1,'\0');payload.push_back(static_cast<char>(name.size()));payload+=name;payload+=install::encode_intent(fixture.installed);
    ASSERT_TRUE(session->put("journal000",payload).ok());
    EXPECT_THROW(publisher->logical_records(),std::runtime_error);
    EXPECT_THROW(mapped_owner().snapshot(),std::runtime_error);
}
TEST_F(RaucMappedJournal, InstallIntentRetryMustConfirmRecordDurability){retry_with_failed_confirmation(0);}
TEST_F(RaucMappedJournal, InstallReceiptRetryMustConfirmRecordDurability){retry_with_failed_confirmation(1);}
TEST_F(RaucMappedJournal, DisarmIntentRetryMustConfirmRecordDurability){retry_with_failed_confirmation(2);}
TEST_F(RaucMappedJournal, DisarmReceiptRetryMustConfirmRecordDurability){retry_with_failed_confirmation(3);}
TEST_F(RaucMappedJournal, ActivationIntentRetryMustConfirmRecordDurability){retry_with_failed_confirmation(4);}
TEST_F(RaucMappedJournal, ActivationReceiptRetryMustConfirmRecordDurability){retry_with_failed_confirmation(5);}

class RaucMappedDispatch:public RaucMappedJournal {
protected:
    void begin(std::size_t count=32){
        make(count,true,mapped::Publisher::Profile::dispatch_v2);installed();fixture.intent.version=2;
        ASSERT_EQ(mapped_owner().prepare_activation(fixture.intent,fixture.intent.before),journal::Begin::published);
    }
    std::filesystem::path resource_path(std::string_view key) const{
        const auto& entries=session->request().records;
        const auto found=std::find_if(entries.begin(),entries.end(),[&](const auto& value){return value.key==key;});
        if(found==entries.end()){throw std::logic_error("missing fixture resource");}
        return record_root.path/("job-"+request.scope.reservation_id)/session->inventory().records[static_cast<std::size_t>(found-entries.begin())+1].path;
    }
    journal::Fd resource_file(std::string_view key) const{return journal::Fd(::open(resource_path(key).c_str(),O_RDWR|O_NOFOLLOW|O_CLOEXEC));}
    activation::Receipt complete(journal::Journal::DispatchReservation& capacity,bool recovered=false){
        return mapped_owner().complete_activation(1,fixture.intent.boot,fixture.installed.source,fixture.intent.after,true,recovered,&capacity);
    }
    void require_observe_after_unacknowledged_marker(){
        EXPECT_FALSE(session->valid());restart();
        const auto state=mapped_owner().snapshot();ASSERT_TRUE(state.staging);
        EXPECT_EQ(sbk::edge::rauc_activation_recovery::choose(state,{},fixture.installed.boot,fixture.installed.source,fixture.intent.before).action,
                  sbk::edge::rauc_activation_recovery::Action::observe);
        EXPECT_THROW(mapped_owner().open_mapped_dispatch(1),std::runtime_error);
    }
};
TEST_F(RaucMappedDispatch, DedicatedOriginalInodesSurviveMarkerReceiptAndReopen){
    begin(5);const auto marker=resource_path("journal-dispatch-marker"),receipt=resource_path("journal-dispatch-receipt");
    struct stat first{},last{};ASSERT_EQ(::stat(marker.c_str(),&first),0);ASSERT_EQ(::stat(receipt.c_str(),&last),0);
    auto capacity=mapped_owner().open_mapped_dispatch(1);ASSERT_TRUE(capacity);
    EXPECT_EQ(capacity->file_inode(),first.st_ino);EXPECT_EQ(capacity->receipt_file_inode(),last.st_ino);
    EXPECT_NE(capacity->file_inode(),capacity->receipt_file_inode());EXPECT_EQ(capacity->capacity_bytes(),8192U);
    EXPECT_THROW(publisher->check_completion_capacity(),std::runtime_error); // Generic pool full; dedicated resources still exist.
    EXPECT_EQ(mapped_owner().prepare_activation_dispatch(1,capacity.get()),journal::Begin::published);
    EXPECT_TRUE(capacity->published());EXPECT_FALSE(capacity->consumed());EXPECT_EQ(capacity->capacity_bytes(),4096U);
    const auto stage=mapped_owner().snapshot().staging;ASSERT_TRUE(stage);EXPECT_EQ(stage->kind,journal::Kind::activation_receipt);
    EXPECT_EQ(session->read("journal-dispatch-marker").payload,activation::dispatch_pending(activation::encode(fixture.intent)));
    const auto done=complete(*capacity);EXPECT_EQ(done.outcome,activation::Readback::activated);
    EXPECT_TRUE(capacity->consumed());EXPECT_EQ(capacity->capacity_bytes(),0U);EXPECT_FALSE(mapped_owner().snapshot().staging);
    struct stat after_marker{},after_receipt{};ASSERT_EQ(::stat(marker.c_str(),&after_marker),0);ASSERT_EQ(::stat(receipt.c_str(),&after_receipt),0);
    EXPECT_EQ(after_marker.st_ino,first.st_ino);EXPECT_EQ(after_receipt.st_ino,last.st_ino);
    EXPECT_EQ(std::distance(std::filesystem::directory_iterator(root),std::filesystem::directory_iterator{}),1);
    restart();EXPECT_TRUE(mapped_owner().latest_activation()->receipt);
    auto recovered=mapped_owner().open_mapped_dispatch(1,true);EXPECT_TRUE(recovered->published());EXPECT_TRUE(recovered->consumed());
    EXPECT_EQ(complete(*recovered),done);EXPECT_THROW(mapped_owner().prepare_activation_dispatch(1,recovered.get()),std::runtime_error);
}
TEST_F(RaucMappedDispatch, PendingMarkerIsObserveOnlyAfterReopenEvenWhenNoGrantWasSent){
    begin();auto capacity=mapped_owner().open_mapped_dispatch(1);
    ASSERT_EQ(mapped_owner().prepare_activation_dispatch(1,capacity.get()),journal::Begin::published);restart();
    const auto state=mapped_owner().snapshot();EXPECT_TRUE(state.staging);
    EXPECT_EQ(sbk::edge::rauc_activation_recovery::choose(state,{},fixture.installed.boot,fixture.installed.source,fixture.intent.before).action,
              sbk::edge::rauc_activation_recovery::Action::observe);
    EXPECT_THROW(mapped_owner().open_mapped_dispatch(1),std::runtime_error);
    auto recovery=mapped_owner().open_mapped_dispatch(1,true);
    EXPECT_EQ(mapped_owner().prepare_activation_dispatch(1,recovery.get()),journal::Begin::already_recorded);
    EXPECT_EQ(mapped_owner().complete_activation(1,fixture.installed.boot,fixture.installed.source,fixture.intent.before,true,true,recovery.get()).outcome,
              activation::Readback::unchanged);
}
TEST_F(RaucMappedDispatch, IntentWithoutMarkerStillRequiresNativeRecoveryContext){
    begin();restart();const auto state=mapped_owner().snapshot();EXPECT_FALSE(state.staging);
    EXPECT_EQ(sbk::edge::rauc_activation_recovery::choose(state,{},fixture.installed.boot,fixture.installed.source,fixture.intent.before).action,
              sbk::edge::rauc_activation_recovery::Action::retry_intent);
    auto capacity=mapped_owner().open_mapped_dispatch(1);
    EXPECT_THROW(complete(*capacity),std::runtime_error);
    EXPECT_EQ(mapped_owner().prepare_activation_dispatch(1,capacity.get()),journal::Begin::published);
}
TEST_F(RaucMappedDispatch, NoConcreteResourceAndGenericTerminalCannotBypassDispatch){
    begin();const auto value=activation::observe(activation::encode(fixture.intent),fixture.intent.boot,fixture.intent.source,fixture.intent.after,true,false);ASSERT_TRUE(value);
    EXPECT_THROW(mapped_owner().prepare_activation_dispatch(1),std::runtime_error);
    EXPECT_THROW(mapped_owner().complete_activation(1,fixture.intent.boot,fixture.intent.source,fixture.intent.after,true,false),std::runtime_error);
    EXPECT_THROW(publisher->publish("activation-1-receipt.json",activation::encode(*value),{},{}),std::runtime_error);
    EXPECT_THROW(publisher->publish("activation-1-receipt.next",activation::dispatch_pending(activation::encode(fixture.intent)),{},{}),std::runtime_error);
    EXPECT_EQ(session->read("journal-dispatch-marker").state,sbk::edge::update::RootJobRecordState::unused_bytes);
}
TEST_F(RaucMappedDispatch, MarkerWithoutAckPreventsAnotherGrantAfterSyncFailure){
    begin();auto capacity=mapped_owner().open_mapped_dispatch(1);record_io->wrote=false;record_io->fail_sync_after_write=true;
    EXPECT_THROW(mapped_owner().prepare_activation_dispatch(1,capacity.get()),std::runtime_error);
    require_observe_after_unacknowledged_marker();
}
TEST_F(RaucMappedDispatch, MarkerCloseFailureAlsoRetainsConservativeDispatchPresence){
    begin();auto capacity=mapped_owner().open_mapped_dispatch(1);record_io->wrote=false;record_io->fail_close_after_write=true;
    EXPECT_THROW(mapped_owner().prepare_activation_dispatch(1,capacity.get()),std::runtime_error);
    require_observe_after_unacknowledged_marker();
}
TEST_F(RaucMappedDispatch, PartialMarkerRemainsRecoveryRequiredWithoutCleanupOrOverwrite){
    begin();auto capacity=mapped_owner().open_mapped_dispatch(1);record_io->wrote=false;record_io->partial_write=true;
    EXPECT_THROW(mapped_owner().prepare_activation_dispatch(1,capacity.get()),std::runtime_error);EXPECT_FALSE(session->valid());
    const auto path=resource_path("journal-dispatch-marker");const auto before=file_test::get(path);EXPECT_FALSE(before.empty());
    publisher.reset();store.reset();auto files=sbk::edge::platform::linux::open_durable_files(record_root.path);ASSERT_TRUE(files.ok());
    store=std::make_unique<sbk::edge::update::RootJobRecordStore>(std::move(files.files));
    const auto opened=store->open(request);EXPECT_FALSE(opened.ok());EXPECT_EQ(file_test::get(path),before);
}
TEST_F(RaucMappedDispatch, ExpiredDeadlineAndCancelledAdmissionNeverPublishMarker){
    begin();auto capacity=mapped_owner().open_mapped_dispatch(1);sbk::edge::rauc_record_publication::Work work;
    work.deadline=std::chrono::steady_clock::now()-std::chrono::seconds(1);
    EXPECT_THROW(mapped_owner().prepare_activation_dispatch(1,capacity.get(),work),std::runtime_error);
    const auto bytes=file_test::get(resource_path("journal-dispatch-marker"));EXPECT_TRUE(std::all_of(bytes.begin(),bytes.end(),[](char c){return c=='\0';}));
    restart();capacity=mapped_owner().open_mapped_dispatch(1);work={};work.admitted=[](const void*) noexcept{return false;};
    EXPECT_THROW(mapped_owner().prepare_activation_dispatch(1,capacity.get(),work),std::runtime_error);
    const auto after=file_test::get(resource_path("journal-dispatch-marker"));EXPECT_EQ(after,bytes);
}
TEST_F(RaucMappedDispatch, LostExtentFailsBeforeMarkerAndIsNeverReallocated){
    begin();auto capacity=mapped_owner().open_mapped_dispatch(1);auto file=resource_file("journal-dispatch-marker");ASSERT_GE(file.get(),0);
    ASSERT_EQ(::fallocate(file.get(),FALLOC_FL_PUNCH_HOLE|FALLOC_FL_KEEP_SIZE,0,4096),0);
    struct stat before{},after{};ASSERT_EQ(::fstat(file.get(),&before),0);
    EXPECT_THROW(mapped_owner().prepare_activation_dispatch(1,capacity.get()),std::runtime_error);
    ASSERT_EQ(::fstat(file.get(),&after),0);EXPECT_EQ(after.st_blocks,before.st_blocks);EXPECT_EQ(after.st_size,before.st_size);
}
TEST_F(RaucMappedDispatch, ResourceOutlivingAdapterCannotUseDanglingOwner){
    begin();auto resource=publisher->reserve_dispatch(activation::encode(fixture.intent),false);publisher.reset();
    EXPECT_THROW(resource->check(directory.get(),lease.get(),::geteuid(),::getegid(),activation::encode(fixture.intent)),std::runtime_error);
    EXPECT_THROW(resource->publish_marker({}),std::runtime_error);
}
TEST_F(RaucMappedDispatch, ResourceRejectsForeignActualRootAndIntent){
    begin();auto resource=publisher->reserve_dispatch(activation::encode(fixture.intent),false);file_test::TempRoot other;
    const journal::Fd foreign(::open(other.path.c_str(),O_RDONLY|O_DIRECTORY|O_CLOEXEC));ASSERT_GE(foreign.get(),0);
    EXPECT_THROW(resource->check(foreign.get(),lease.get(),::geteuid(),::getegid(),activation::encode(fixture.intent)),std::runtime_error);
    auto intent=fixture.intent;intent.operation=std::string(32,'f');
    EXPECT_THROW(resource->check(directory.get(),lease.get(),::geteuid(),::getegid(),activation::encode(intent)),std::runtime_error);
    EXPECT_FALSE(resource->published());
}
TEST_F(RaucMappedDispatch, ReceiptWithoutDedicatedMarkerIsRejectedOnRead){
    begin();const auto value=activation::observe(activation::encode(fixture.intent),fixture.intent.boot,fixture.intent.source,fixture.intent.after,true,false);ASSERT_TRUE(value);
    ASSERT_TRUE(session->put("journal-dispatch-receipt",activation::encode(*value)).ok());
    EXPECT_THROW(mapped_owner().snapshot(),std::runtime_error);
    EXPECT_THROW(publisher->logical_records(),std::runtime_error);
}
TEST_F(RaucMappedDispatch, ReceiptFailureNeverHidesTheDurableMarker){
    begin();auto capacity=mapped_owner().open_mapped_dispatch(1);ASSERT_EQ(mapped_owner().prepare_activation_dispatch(1,capacity.get()),journal::Begin::published);
    record_io->wrote=false;record_io->fail_sync_after_write=true;EXPECT_THROW(complete(*capacity),std::runtime_error);restart();
    const auto state=mapped_owner().snapshot();ASSERT_TRUE(state.latest_activation->receipt);EXPECT_FALSE(state.staging);
    auto recovered=mapped_owner().open_mapped_dispatch(1,true);EXPECT_EQ(complete(*recovered).outcome,activation::Readback::activated);
    EXPECT_EQ(session->read("journal-dispatch-marker").payload,activation::dispatch_pending(activation::encode(fixture.intent)));
}
TEST_F(RaucMappedDispatch, ProfileTwoCannotReopenProfileOneOrExceedThePhysicalLimit){
    begin();EXPECT_THROW(mapped::Publisher(session,directory.get(),lease.get(),fixture.installed,false,::geteuid(),::getegid()),std::runtime_error);
    EXPECT_EQ(mapped::Publisher::request(request.scope,124,mapped::Publisher::Profile::dispatch_v2).records.size(),127U);
    EXPECT_THROW(mapped::Publisher::request(request.scope,125,mapped::Publisher::Profile::dispatch_v2),std::runtime_error);
}
TEST_F(RaucMappedDispatch, StopRequestPreventsMarkerWithoutChangingReservedBytes){
    begin();auto capacity=mapped_owner().open_mapped_dispatch(1);std::stop_source stop;stop.request_stop();
    sbk::edge::rauc_record_publication::Work work;work.stop=stop.get_token();
    EXPECT_THROW(mapped_owner().prepare_activation_dispatch(1,capacity.get(),work),std::runtime_error);
    const auto bytes=file_test::get(resource_path("journal-dispatch-marker"));
    EXPECT_TRUE(std::all_of(bytes.begin(),bytes.end(),[](char c){return c=='\0';}));
}
TEST_F(RaucMappedDispatch, CutAfterMarkerDurabilityCannotReachCallerContinuation){
    begin();auto capacity=mapped_owner().open_mapped_dispatch(1);bool continuation=false,observed_durable=false;
    {
        journal::Journal writer(directory.get(),lease.get(),journal::DisarmPolicy::required,::geteuid(),::getegid(),[&](journal::PublishStep step){
            EXPECT_EQ(step,journal::PublishStep::directory_synced);
            const auto record=session->read("journal-dispatch-marker");observed_durable=record.ok()&&record.payload==activation::dispatch_pending(activation::encode(fixture.intent));
            throw std::runtime_error("cut after durable marker");
        },journal::FallbackPolicy::supported,publisher.get());
        EXPECT_THROW({(void)writer.prepare_activation_dispatch(1,capacity.get());continuation=true;},std::runtime_error);
    }
    EXPECT_TRUE(observed_durable);EXPECT_FALSE(continuation);restart();EXPECT_TRUE(mapped_owner().snapshot().staging);
}
TEST_F(RaucMappedDispatch, ForkedWriterExitAfterMarkerRetainsOriginalInodeAndObserveState){
    begin();const auto pid=::fork();ASSERT_GE(pid,0);
    if(pid==0){
        try{
            auto capacity=mapped_owner().open_mapped_dispatch(1);
            journal::Journal writer(directory.get(),lease.get(),journal::DisarmPolicy::required,::geteuid(),::getegid(),[](journal::PublishStep){::_exit(7);},
                journal::FallbackPolicy::supported,publisher.get());
            (void)writer.prepare_activation_dispatch(1,capacity.get());
        }catch(...){::_exit(8);}::_exit(9);
    }
    int status{};ASSERT_EQ(::waitpid(pid,&status,0),pid);ASSERT_TRUE(WIFEXITED(status));EXPECT_EQ(WEXITSTATUS(status),7);
    restart();const auto state=mapped_owner().snapshot();ASSERT_TRUE(state.staging);
    auto capacity=mapped_owner().open_mapped_dispatch(1,true);EXPECT_TRUE(capacity->published());EXPECT_FALSE(capacity->consumed());
    EXPECT_EQ(mapped_owner().prepare_activation_dispatch(1,capacity.get()),journal::Begin::already_recorded);
}
}  // namespace
