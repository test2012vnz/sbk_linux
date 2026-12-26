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
#include "rauc_config_reservation.hpp"
#include "rauc_config_generation_recovery.hpp"
#include "rauc_config_retention.hpp"
#include "rauc_lineage_checkpoint.hpp"
#include "rauc_health_checkpoint.hpp"
#include "rauc_health_checkpoint_store.hpp"
#include "rauc_health_window.hpp"
#include "rauc_health_window_recovery.hpp"
#include "rauc_health_native.hpp"
#include "support/durable_test_support.hpp"

#include <gtest/gtest.h>
#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <future>
#include <iterator>
#include <stdexcept>
#include <string>
#include <string_view>
#include <stop_token>
#include <tuple>
#include <utility>
#include <vector>
#include <sys/wait.h>
#include <sys/socket.h>
#include <linux/falloc.h>

namespace sbk::edge::rauc_config_branch_abandonment {
struct ManagerWorkerChannelTestAccess {
    static bool authorized(int channel,pid_t peer,uid_t uid,gid_t gid,const storage::FileOperation& work) {
        return ManagerWorker::receive(channel,peer,uid,gid,work)==ManagerWorker::Frame::authorize;
    }
    static bool request(int channel) {
        return ManagerWorker::send(channel,ManagerWorker::Frame::authorize);
    }
};
}  // namespace sbk::edge::rauc_config_branch_abandonment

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

    explicit ActivationFixture(Slot source = Slot::a, std::uint32_t generation = 1) : installed(intent_for(source)) {
        installed.generation = generation;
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
        const update::Identity job=sbk::edge::rauc_activation_recovery::nonce(fixture.installed.job);
        const auto& image=current==fixture.installed.target?fixture.installed.candidate_sha256:fixture.installed.source_sha256;
        update::Digest release{};
        for(std::size_t i=0;i<release.size();++i){
            release[i]=static_cast<unsigned char>(std::stoul(image.substr(i*2U,2),nullptr,16));
        }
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

namespace lineage = sbk::edge::rauc_lineage_checkpoint;

struct LineageFixture {
    ActivationFixture installed;
    HealthFixture health;
    sbk::edge::storage::ConfigInstallContext context;
    sbk::edge::storage::ConfigBranchSelections selection;
    lineage::Payload payload;

    explicit LineageFixture(std::uint32_t generation = 5) : installed(Slot::a, generation), health(installed, Slot::b) {
        using sbk::edge::storage::ConfigBranchSlotSelection;
        const auto id = [](unsigned n) { return file_test::identifier(n); };
        const ConfigBranchSlotSelection source{"slot-a", digest('d'), 3, id(1), id(2), id(3), id(4), 1,
            {id(5), "local", id(6), 3, id(7)}, {}};
        const ConfigBranchSlotSelection target{"slot-b", installed.installed.release_sha256, installed.installed.generation,
            installed.installed.job, installed.installed.job, id(8), id(4), 1, {id(9), "local", id(10), 5, id(11)}, {}};
        context = {id(12), generation, {lineage_for(source), lineage_for(target)}};
        selection = {id(13), id(14), generation, {source, target}};
        payload.revision = 1;
        payload.generation = installed.installed.generation;
        payload.context = *sbk::edge::storage::encode_config_install_context(context);
        payload.selection = *sbk::edge::storage::encode_config_branch_selections(selection);
        const auto disabled = disarm::bind(installed.installed, id(15), digest('e'), installed.installed.nor_before);
        const auto disarm_intent = disarm::encode(disabled);
        const auto disarm_receipt = *disarm::observe(disarm_intent, disabled.boot, disabled.source, disabled.after, true, false);
        const auto activation_receipt = *activation::observe(health.activation_intent, installed.intent.boot,
            installed.intent.source, installed.intent.after, true, false);
        const auto last_good = good::encode(good::make(health.evidence(), health.running, health.nor, 1, {}));
        payload.last_good_sha256 = install::record::sha(last_good);
        payload.witnesses = {{journal::Leaf{generation, journal::Kind::disarm_intent}.name(), disarm_intent},
            {journal::Leaf{generation, journal::Kind::disarm_receipt}.name(), disarm::encode(disarm_receipt)},
            {journal::Leaf{generation, journal::Kind::intent}.name(), health.install_intent},
            {journal::Leaf{generation, journal::Kind::receipt}.name(), health.install_receipt},
            {journal::Leaf{generation, journal::Kind::activation_intent}.name(), health.activation_intent},
            {journal::Leaf{generation, journal::Kind::activation_receipt}.name(), activation::encode(activation_receipt)},
            {journal::Leaf{generation, journal::Kind::last_good, 1}.name(), last_good},
            {"healthy-" + health.operation + "-intent.json", health.health_intent},
            {"healthy-" + health.operation + "-receipt.json", health.health_receipt}};
    }

    static sbk::edge::storage::ConfigInstalledSlot lineage_for(const sbk::edge::storage::ConfigBranchSlotSelection& slot) {
        return {slot.slot, slot.release_sha256, slot.install_generation, slot.install_operation_id, slot.job_id};
    }

    static lineage::Verified verify(const lineage::Payload& selected) {
        const auto bytes = lineage::encode(selected);
        return lineage::verify(bytes, {0, selected.revision, install::record::sha(bytes)});
    }

    sbk::edge::rauc_record_publication::Records successor(install::Intent next, std::string predecessor) const {
        const auto disabled = disarm::bind(next, file_test::identifier(16), std::move(predecessor), health.nor);
        const auto disarm_intent = disarm::encode(disabled);
        return {{journal::Leaf{next.generation, journal::Kind::disarm_intent}.name(), disarm_intent},
            {journal::Leaf{next.generation, journal::Kind::disarm_receipt}.name(),
                disarm::encode(*disarm::observe(disarm_intent, disabled.boot, disabled.source, disabled.after, true, false))},
            {journal::Leaf{next.generation, journal::Kind::intent}.name(), install::encode_intent(next)}};
    }
};

TEST(RaucLineageCheckpoint, VerifiesTerminalWitnessesAndRequiresExactNextGeneration) {
    const LineageFixture fixture;
    const auto verified = LineageFixture::verify(fixture.payload);
    ASSERT_TRUE(verified.boundary.state().latest_good);
    EXPECT_EQ(verified.generation, 5U);
    EXPECT_EQ(journal::next_generation(verified.boundary.state()), 6U);

    auto next = intent_for(fixture.health.running);
    next.generation = 6;
    next.boot = fixture.health.boot;
    next.job = file_test::identifier(17);
    const auto& predecessor = verified.boundary.state().latest_good->value;
    next.source_sha256 = predecessor.source_sha256;
    next.target_before_sha256 = predecessor.other_sha256;
    next.candidate_sha256 = digest('f');
    const slots::SlotRoles roles{fixture.health.running};
    auto disabled = slots::variables(fixture.health.sector);
    disabled[roles.target().counter] = "0";
    next.nor_before = nor::stamp(seal_state(disabled), roles);
    const auto replay = [&](const auto& records, bool with_checkpoint) {
        journal::HistoryIndex index(journal::DisarmPolicy::required, journal::FallbackPolicy::supported);
        for (const auto& [name, ignored] : records) { (void)ignored; index.add(name); }
        const auto read = [&](const std::string& name) -> const std::string& { return records.at(name); };
        return with_checkpoint ? index.verify_after_checkpoint(verified.boundary, read) : index.verify(read);
    };
    const auto snapshot = replay(fixture.successor(next, fixture.payload.last_good_sha256), true);
    ASSERT_TRUE(snapshot.latest && snapshot.previous_good);
    EXPECT_EQ(snapshot.latest->intent.generation, 6U);
    EXPECT_EQ(snapshot.previous_good->value, predecessor);
    EXPECT_THROW(replay(fixture.successor(next, fixture.payload.last_good_sha256), false), std::runtime_error);
    EXPECT_THROW(replay(fixture.successor(next, digest('c')), true), std::runtime_error);
    auto wrong_pair = next;
    wrong_pair.target_before_sha256 = digest('c');
    EXPECT_THROW(replay(fixture.successor(wrong_pair, fixture.payload.last_good_sha256), true), std::runtime_error);
    ++next.generation;
    EXPECT_THROW(replay(fixture.successor(next, fixture.payload.last_good_sha256), true), std::runtime_error);

    auto tampered = fixture.payload;
    tampered.witnesses.erase("healthy-" + fixture.health.operation + "-receipt.json");
    EXPECT_THROW(LineageFixture::verify(tampered), std::out_of_range);
    tampered = fixture.payload;
    tampered.last_good_sha256 = digest('c');
    EXPECT_THROW(LineageFixture::verify(tampered), std::runtime_error);
}

TEST(RaucLineageCheckpoint, FullArchiveQuotaCanPlanFactoryRetirementAfterBothSlotsAdvance) {
    namespace retention = sbk::edge::rauc_config_retention;
    namespace storage = sbk::edge::storage;
    LineageFixture fixture;
    fixture.selection.slots.front().install_generation = 1;
    fixture.context.slots.front() = LineageFixture::lineage_for(fixture.selection.slots.front());
    const auto selected = storage::parse_config_branch_selections(*storage::encode_config_branch_selections(fixture.selection));
    ASSERT_TRUE(selected.document);
    const auto node = [](unsigned inode) { return lineage::encode_node({1, inode}); };
    const install::Json archived = {{"generation", 0U}, {"manifest_sha256", digest('a')}, {"selected_verified", false},
        {"archive_status", "verified"}, {"record_status", "published"}, {"draft", nullptr}, {"temporary_draft", nullptr},
        {"job", nullptr}, {"install_operation", nullptr}, {"record_reservations", install::Json::array()},
        {"metadata_reservations", install::Json::array()}, {"record_sha256", digest('b')}, {"record", node(3)},
        {"archive_directory", node(6)}, {"archive_owner_lock", node(7)}, {"archive_file", node(8)},
        {"bundle", {{"job", file_test::identifier(20)}, {"sha256", digest('c')}, {"bytes", 4096U}}}};
    install::Json report = {{"blockers", {{{"reason", "archive_quota"}}}}, {"slots", {{{"slot", "slot-a"},
        {"reference_root", {{"directory", node(1)}, {"owner_lock", node(2)}}},
        {"archive_root", {{"directory", node(4)}, {"owner_lock", node(5)}}}, {"archives", {archived}}}}}};
    EXPECT_TRUE(retention::archive_inventory_ready(report));
    const auto proposal = retention::plan_retirement_checkpoint({}, fixture.context, *selected.document, {}, {}, {},
        install::Json::array(), report);
    ASSERT_TRUE(proposal && proposal->retirement);
    EXPECT_EQ(proposal->generation, 0U);
    EXPECT_TRUE(proposal->witnesses.empty());
    EXPECT_TRUE(proposal->retirement->reservations.empty());
    ASSERT_EQ(proposal->retirement->archives.size(), 1U);
    EXPECT_EQ(proposal->retirement->archives.front().bundle, (lineage::Node{1, 8}));
    const auto verified = LineageFixture::verify(*proposal);
    EXPECT_FALSE(verified.boundary.state().latest_good);
    EXPECT_EQ(verified.retirement, proposal->retirement);
    auto legacy = *proposal;
    legacy.retirement.reset();
    EXPECT_THROW(LineageFixture::verify(legacy), std::runtime_error);
    fixture.context.slots.front().generation = 0;
    EXPECT_FALSE(retention::plan_retirement_checkpoint({}, fixture.context, *selected.document, {}, {}, {},
        install::Json::array(), report));
    report["blockers"].push_back({{"reason", "archive_recovery"}});
    EXPECT_FALSE(retention::archive_inventory_ready(report));
}

TEST(RaucLineageCheckpoint, RollingFactoryScopeRequiresOneUnselectedFactoryArchivePerAdvancedSlot) {
    namespace retention=sbk::edge::rauc_config_retention;
    sbk::edge::storage::ConfigInstallContext context;
    context.slots={{"slot-a",digest('a'),2,file_test::identifier(2),file_test::identifier(2)},
        {"slot-b",digest('b'),1,file_test::identifier(1),file_test::identifier(1)}};
    lineage::RetirementPlan plan;
    plan.archives.resize(2);
    plan.archives[0].slot="slot-a";
    plan.archives[1].slot="slot-b";
    EXPECT_TRUE(retention::factory_rolling_scope(context,plan));
    const sbk::edge::platform::linux::NorBootPolicy policy{"nor",0,0,0,0,0,
        {{"slot-b","B","root-b"},{"slot-a","A","root-a"}}};
    EXPECT_TRUE(retention::factory_retirement_pair(context,policy));
    {
        auto early=context;
        early.slots.front().generation=0;
        EXPECT_FALSE(retention::factory_rolling_scope(early,plan));
        EXPECT_FALSE(retention::factory_retirement_pair(early,policy));
        early.slots.front().generation=4;
        early.slots.back().generation=3;
        EXPECT_FALSE(retention::factory_retirement_pair(early,policy));
    }
    auto wrong=plan;
    wrong.archives.back().slot="slot-a";
    EXPECT_FALSE(retention::factory_rolling_scope(context,wrong));
    wrong=plan;
    wrong.archives.back().generation=1;
    EXPECT_FALSE(retention::factory_rolling_scope(context,wrong));
    wrong=plan;
    wrong.reservations.emplace_back();
    EXPECT_FALSE(retention::factory_rolling_scope(context,wrong));
}

TEST(RaucLineageCheckpoint, RollingFactoryPolicyBindsEachSelectedJobToItsOwnWindowAndReservation) {
    namespace retention=sbk::edge::rauc_config_retention;
    const std::string old_id(32,'1'), running_id(32,'2'), old_metadata(32,'3'), running_metadata(32,'4');
    const install::Json metadata={{"context_root","/state/context"},{"selection_root","/state/selection"},
        {"jobs_root","/state/jobs"},{"reservation_id",running_metadata}};
    const install::Json records={{"root","/state/records"},{"generic_count",32U},{"reservation_id",running_id},
        {"lineage_checkpoint","/state/lineage"},{"health_window_root","/state/health-a"},
        {"retained_health_windows",{{old_id,"/state/health-b"}}}};
    const sbk::edge::rauc_journal_slots::Retained::HealthRoots roots{{old_id,"/state/health-b"},{running_id,"/state/health-a"}};
    auto retained_metadata=metadata,retained_records=records;
    retained_metadata["reservation_id"]=old_metadata;
    retained_records["reservation_id"]=old_id;
    retained_records["health_window_root"]="/state/health-b";
    retained_records.erase("retained_health_windows");
    retained_records.erase("lineage_checkpoint");
    install::Json health={{"mount_namespace","inherited-private-lab"},{"metadata",retained_metadata},
        {"records",retained_records},{"health_window_root","/state/health-b"}};
    EXPECT_NO_THROW(retention::require_factory_health_inputs(health,metadata,records,old_metadata,old_id,roots));
    EXPECT_THROW(retention::require_factory_health_inputs(health,metadata,records,running_metadata,running_id,roots),std::runtime_error);
    health["records"]["root"]="/state/other";
    EXPECT_THROW(retention::require_factory_health_inputs(health,metadata,records,old_metadata,old_id,roots),std::runtime_error);
    health["records"]=retained_records;
    health["records"]["retained_health_windows"]={{running_id,"/state/other-window"}};
    EXPECT_THROW(retention::require_factory_health_inputs(health,metadata,records,old_metadata,old_id,roots),std::runtime_error);
}

TEST(RaucLineageCheckpoint, RetainedJobMustMatchTheSelectedSlotAndReset) {
    namespace retention=sbk::edge::rauc_config_retention;
    const LineageFixture fixture;
    const auto& historical=fixture.selection.slots.back();
    const auto& slot=fixture.context.slots.back();
    sbk::edge::update::RootConfigPublicationRequest request{"slot-a",1,1,historical};
    EXPECT_TRUE(retention::matches_retained_slot_job(request,slot,fixture.selection));
    ++request.target.reset_generation;
    EXPECT_FALSE(retention::matches_retained_slot_job(request,slot,fixture.selection));
    request.target=historical;
    request.target.install_operation_id=file_test::identifier(80);
    EXPECT_FALSE(retention::matches_retained_slot_job(request,slot,fixture.selection));
    request.target=historical;
    auto wrong_slot=slot;
    ++wrong_slot.generation;
    EXPECT_FALSE(retention::matches_retained_slot_job(request,wrong_slot,fixture.selection));
}

TEST(RaucLineageCheckpoint, RetentionDiagnosticsSeparateMetadataFailuresAndReportTheOriginalWindow) {
    namespace retention=sbk::edge::rauc_config_retention;
    using namespace sbk::edge::update;
    namespace storage=sbk::edge::storage;
    LineageFixture fixture;
    auto selection=storage::parse_config_branch_selections(fixture.payload.selection);
    ASSERT_TRUE(selection.document);
    RootConfigPublicationResult expected{storage::StoreOutcome::loaded,sbk::edge::platform::FileError::none,
        RootConfigPublicationPhase::complete,false,std::make_shared<const storage::ConfigInstallContext>(fixture.context),selection.document,{}};
    auto bad_context=fixture.context;
    ++bad_context.revision;
    auto bad_selection=fixture.selection;
    ++bad_selection.revision;
    const auto different=storage::parse_config_branch_selections(*storage::encode_config_branch_selections(bad_selection));
    ASSERT_TRUE(different.document);
    struct DiagnosticClock final : UpdateClock {
        ClockPair sample{1000,1000};
        std::optional<ClockPair> now() const noexcept override {return sample;}
    } clock;
    std::stop_source stop;
    const UpdateWindow window{clock,clock.sample,2000,5,stop.get_token()};
    const auto started=std::chrono::steady_clock::now();
    const auto check=[&](const RootConfigPublicationResult& latest) {
        retention::RecheckDiagnostic diagnostic(window,started,started+std::chrono::seconds(30));
        retention::require_unchanged_metadata(diagnostic,expected,latest);
    };
    testing::internal::CaptureStderr();
    EXPECT_NO_THROW(check(expected));
    EXPECT_TRUE(testing::internal::GetCapturedStderr().empty());
    for(const char* phase:{"metadata_readback","metadata_phase","metadata_context","metadata_selection"}) {
        SCOPED_TRACE(phase);
        auto latest=expected;
        const std::string_view name(phase);
        if(name=="metadata_readback") { latest.context.reset();latest.file_error=sbk::edge::platform::FileError::cancelled; }
        if(name=="metadata_phase") { latest.phase=RootConfigPublicationPhase::incomplete; }
        if(name=="metadata_context") { latest.context=std::make_shared<const storage::ConfigInstallContext>(bad_context); }
        if(name=="metadata_selection") { latest.selection=different.document; }
        testing::internal::CaptureStderr();
        EXPECT_THROW(check(latest),std::runtime_error);
        const auto line=testing::internal::GetCapturedStderr();
        EXPECT_NE(line.find(std::string("phase=")+phase+" code="),std::string::npos);
        EXPECT_NE(line.find("remaining_ms=1000 open=1 steady_open=1 stop=0"),std::string::npos);
    }
    clock.sample={2001,2001};
    stop.request_stop();
    std::string native_line;
    testing::internal::CaptureStderr();
    try {
        retention::RecheckDiagnostic diagnostic(window,started,started-std::chrono::seconds(1));
        diagnostic.require(false,"signed_pair",5);
    } catch (const std::runtime_error&) {}
    native_line=testing::internal::GetCapturedStderr();
    EXPECT_NE(native_line.find("phase=signed_pair code=5"),std::string::npos);
    EXPECT_NE(native_line.find("remaining_ms=-1 open=0 steady_open=0 stop=1"),std::string::npos);
}

TEST(RaucLineageCheckpoint, B8RecheckReportsOnlyTheFirstFailureAndStopsLoggingAfterSuccess) {
    namespace retention=sbk::edge::rauc_config_retention;
    using namespace sbk::edge::update;
    struct Clock final : UpdateClock {
        std::optional<ClockPair> now() const noexcept override {return ClockPair{1000,1000};}
    } clock;
    const UpdateWindow window{clock,*clock.now(),2000,5,{}};
    const auto started=std::chrono::steady_clock::now();
    bool checked_later_guard{};
    const auto verify=[&](bool exact_reservations) {
        std::optional<retention::RecheckDiagnostic> diagnostic(std::in_place,window,started,
            started+std::chrono::seconds(30));
        diagnostic->require(exact_reservations,"b8_reservations",0,"B8 observation inputs changed");
        checked_later_guard=true;
        diagnostic->require(true,"b8_records",0,"B8 observation inputs changed");
        diagnostic.reset();
        throw std::runtime_error("later transaction failure");
    };
    testing::internal::CaptureStderr();
    EXPECT_THROW(verify(false),std::runtime_error);
    const auto failure=testing::internal::GetCapturedStderr();
    EXPECT_FALSE(checked_later_guard);
    EXPECT_NE(failure.find("phase=b8_reservations code=0"),std::string::npos);
    EXPECT_NE(failure.find("remaining_ms=1000 open=1 steady_open=1 stop=0"),std::string::npos);
    EXPECT_EQ(std::count(failure.begin(),failure.end(),'\n'),1);
    testing::internal::CaptureStderr();
    EXPECT_THROW(verify(true),std::runtime_error);
    EXPECT_TRUE(testing::internal::GetCapturedStderr().empty());
    EXPECT_TRUE(checked_later_guard);
}

TEST(RaucLineageCheckpoint, ReadOnlyPairRecheckBindsBothSlotsAndTheOriginalWindow) {
    namespace retention=sbk::edge::rauc_config_retention;
    using namespace sbk::edge::update;
    struct PairClock final : UpdateClock {
        ClockPair sample{1000,1001};
        std::optional<ClockPair> now() const noexcept override { return sample; }
    } clock;
    std::stop_source stop;
    const UpdateWindow operation{clock,clock.sample,4000,5,stop.get_token()};
    const auto started=std::chrono::steady_clock::now();
    const auto deadline=started+std::chrono::seconds(3);
    retention::InspectedPairIdentity initial{};
    initial[0].slot="rootfs-a";
    initial[1].slot="rootfs-b";
    for (std::size_t i=0; i<initial.size(); ++i) {
        auto& slot=initial[i];
        slot.reference[0]=static_cast<unsigned char>(23U+i);
        slot.manifest[0]=static_cast<unsigned char>(25U+i);
        slot.reference_node={1,10U+i};
        slot.artifact_nodes={{{1,30U+i},{1,40U+i},{1,50U+i}}};
        slot.device={254,static_cast<unsigned>(i)};
    }
    const auto verify=[&](const auto& observed, auto limit) {
        retention::RecheckDiagnostic diagnostic(operation,started,limit);
        retention::require_inspect_pair(diagnostic,initial,observed,operation,limit);
    };
    clock.sample={1600,1601};
    EXPECT_NO_THROW(verify(initial,deadline));
    using Mutation=void(*)(retention::InspectedSlotIdentity&);
    const std::array<Mutation,7> mutations{
        [](auto& slot) { slot.slot="rootfs-other"; }, [](auto& slot) { ++slot.reference[0]; },
        [](auto& slot) { ++slot.manifest[0]; }, [](auto& slot) { ++slot.reference_node.inode; },
        [](auto& slot) { ++slot.artifact.bytes; }, [](auto& slot) { ++slot.artifact_nodes[2].inode; },
        [](auto& slot) { ++slot.device.minor; }
    };
    for(std::size_t slot=0;slot<initial.size();++slot){
        SCOPED_TRACE(slot);
        for(const auto mutate:mutations){
            auto changed=initial;
            mutate(changed[slot]);
            EXPECT_THROW(verify(changed,deadline),std::runtime_error);
        }
    }
    EXPECT_THROW(verify(initial,started),std::runtime_error);
    clock.sample={4000,4001};
    EXPECT_THROW(verify(initial,deadline),std::runtime_error);
    clock.sample={1601,1602};
    stop.request_stop();
    EXPECT_THROW(verify(initial,deadline),std::runtime_error);
    EXPECT_EQ(initial[0].reference_node.inode,10U);
}

TEST(RaucLineageCheckpoint, PairIdentityAtPublishCutKeepsTheOriginalOperationWindow) {
    namespace retention=sbk::edge::rauc_config_retention;
    using namespace sbk::edge::update;
    struct PairClock final : UpdateClock {
        ClockPair sample{1000,1000};
        std::optional<ClockPair> now() const noexcept override {return sample;}
    };
    const LineageFixture fixture;
    retention::InspectedPairIdentity initial{};
    initial[0].slot="slot-a";
    initial[1].slot="slot-b";
    initial[1].reference_node={1,2};
    enum class Change { same, reference, device, stop, expiry };
    for(const auto change:{Change::same,Change::reference,Change::device,Change::stop,Change::expiry}){
        SCOPED_TRACE(static_cast<int>(change));
        file_test::TempRoot root;
        ASSERT_TRUE(file_test::files(root.path));
        PairClock clock;
        std::stop_source stop;
        const UpdateWindow operation{clock,clock.sample,31'000,5,stop.get_token()};
        const auto started=std::chrono::steady_clock::now();
        const auto deadline=started+std::chrono::seconds(30);
        lineage::Writer::prepare_capacity(root.path,{},operation);
        unsigned verified{};
        const auto publish=[&]{
            return lineage::Writer::publish(root.path,{},fixture.payload,operation,[&](lineage::CommitStep cut){
                if(cut!=lineage::CommitStep::head_staged){return;}
                auto measured=initial;
                // Inventory consumed the earlier 500 ms observation. The
                // fixture supplies a newly measured pair for this cut.
                clock.sample={2000,2000};
                if(change==Change::reference){++measured[1].reference_node.inode;}
                if(change==Change::device){++measured[0].device.minor;}
                if(change==Change::stop){stop.request_stop();}
                if(change==Change::expiry){clock.sample={31'000,31'000};}
                retention::RecheckDiagnostic diagnostic(operation,started,deadline);
                retention::require_inspect_pair(diagnostic,initial,measured,operation,deadline);
                ++verified;
            });
        };
        if(change==Change::same){
            EXPECT_TRUE(publish().changed);
            EXPECT_EQ(verified,1U);
            EXPECT_TRUE(std::filesystem::exists(root.path/lineage::active_file));
        }else{
            EXPECT_THROW(publish(),std::runtime_error);
            EXPECT_EQ(verified,0U);
            EXPECT_FALSE(std::filesystem::exists(root.path/lineage::active_file));
        }
    }
}

TEST(RaucLineageCheckpoint, ArchiveReclamationResumesEachNamespaceStepAndPreservesTheOtherArchive) {
    namespace reclaim=sbk::edge::rauc_config_archive_reclamation;
    namespace native=sbk::edge::platform::linux;
    namespace platform=sbk::edge::platform;
    using namespace sbk::edge::boot_effect_lab;
    const std::array<std::string_view,4> cuts{"publish","archive_lock","rmdir","reference"};
    for(const auto cut:cuts){
        SCOPED_TRACE(cut);
        file_test::TempRoot refs,archives,source;
        const std::string leaf="slot-a-g0-"+digest('a');
        const auto stage_path=archives.path/leaf;
        const auto record=leaf+".json";
        const sbk::edge::update::development::InstalledSlotPaths paths{stage_path,{refs.path,record,0},{}};
        const std::string reference="committed installed reference";
        const std::string bytes="archive payload";
        file_test::put(refs.path/record,reference);
        file_test::put(refs.path/"another-reference.json","retained");
        file_test::put(source.path/"source.raucb",bytes);
        auto refs_fs=file_test::files(refs.path);
        auto archives_fs=file_test::files(archives.path);
        ASSERT_TRUE(archives_fs->open_root(leaf,platform::FileRootMode::create).ok());
        ASSERT_TRUE(archives_fs->open_root("another-archive",platform::FileRootMode::create).ok());
        const native::StagingLimits limits{1024*1024,2*1024*1024,0};
        const native::ArtifactIdentity id{{9},hash(bytes.data(),bytes.size()),bytes.size()};
        Clock clock;
        const auto operation=window(clock);
        auto staging=native::open_artifact_staging(stage_path,limits);
        ASSERT_TRUE(staging.store);
        const Fd input(::open((source.path/"source.raucb").c_str(),O_RDONLY|O_CLOEXEC));
        ASSERT_GE(input.get(),0);
        auto artifact=staging.store->import_file(input.get(),id,operation);
        ASSERT_TRUE(artifact.artifact);
        const auto nodes=artifact.artifact->nodes();
        ASSERT_TRUE(nodes);
        artifact.artifact.reset();
        staging.store.reset();

        const auto refs_entries=refs_fs->list("",4);
        const auto archives_entries=archives_fs->list("",4);
        ASSERT_TRUE(refs_entries.ok()&&archives_entries.ok());
        const lineage::RetiredArchive plan{0,"slot-a",digest('a'),{},{},install::record::sha(reference),
            hs(id.job),hs(id.sha256),id.bytes,refs_fs->root_identity().identity,
            reclaim::entry(refs_entries,"owner.lock")->identity,reclaim::entry(refs_entries,record)->identity,
            archives_fs->root_identity().identity,reclaim::entry(archives_entries,"owner.lock")->identity,
            nodes->root,nodes->owner_lock,nodes->artifact};
        const auto faults=std::make_shared<file_test::FaultControl>();
        file_test::FaultFiles refs_with_cut(std::move(refs_fs),faults),archives_with_cut(std::move(archives_fs),faults);
        faults->fault=[&](auto method,auto path,bool after)->std::optional<platform::FileError>{
            if(!after){return {};}
            if(method==cut||(method=="unlink"&&((cut=="archive_lock"&&path.ends_with("/owner.lock"))||
                (cut=="reference"&&path==record)))){return platform::FileError::io;}
            return {};
        };
        EXPECT_THROW(reclaim::reclaim(paths,limits,plan,refs_with_cut,archives_with_cut,operation),std::runtime_error);
        faults->fault={};
        EXPECT_NO_THROW(reclaim::reclaim(paths,limits,plan,refs_with_cut,archives_with_cut,operation));
        EXPECT_NO_THROW(reclaim::reclaim(paths,limits,plan,refs_with_cut,archives_with_cut,operation));
        EXPECT_FALSE(std::filesystem::exists(stage_path));
        EXPECT_FALSE(std::filesystem::exists(archives.path/(leaf+".retiring")));
        EXPECT_FALSE(std::filesystem::exists(refs.path/record));
        EXPECT_TRUE(std::filesystem::exists(archives.path/"another-archive/owner.lock"));
        EXPECT_EQ(file_test::get(refs.path/"another-reference.json"),"retained");
    }
}

TEST(RaucLineageCheckpoint, ReadsOnlyCommittedBankAndFencesReplacementAndReset) {
    const LineageFixture fixture;
    file_test::TempRoot root;
    ASSERT_TRUE(file_test::files(root.path));
    const auto bytes = lineage::encode(fixture.payload);
    auto marker = lineage::Head{0, fixture.payload.revision, install::record::sha(bytes)};
    file_test::put(root.path / lineage::banks.at(0), bytes);
    file_test::put(root.path / lineage::banks.at(1), "torn inactive bank");
    sbk::edge::boot_effect_lab::Clock clock;
    const auto issued = clock.now();
    ASSERT_TRUE(issued);
    const sbk::edge::update::UpdateWindow operation{clock, *issued, issued->monotonic_ms + 5000, 5, {}};
    {
        const lineage::Reader interrupted(root.path, operation);
        EXPECT_FALSE(interrupted.checkpoint());
        EXPECT_NO_THROW(interrupted.check(operation));
    }
    marker.sha256 = digest('a');
    file_test::put(root.path / lineage::active_file, lineage::encode_head(marker));
    EXPECT_THROW(lineage::Reader(root.path, operation), std::runtime_error);
    marker.sha256 = install::record::sha(bytes);
    file_test::put(root.path / lineage::active_file, lineage::encode_head(marker));
    const lineage::Reader published(root.path, operation);
    ASSERT_TRUE(published.checkpoint());
    const auto selected = sbk::edge::storage::parse_config_branch_selections(fixture.payload.selection);
    ASSERT_TRUE(selected.document);
    EXPECT_TRUE(published.checkpoint()->matches_metadata(fixture.context, *selected.document));
    auto current = fixture.context;
    ++current.revision;
    EXPECT_TRUE(published.checkpoint()->matches_metadata(current, *selected.document));
    auto reset = fixture.selection;
    ++reset.revision;
    ++reset.slots.front().reset_generation;
    const auto newer = sbk::edge::storage::parse_config_branch_selections(*sbk::edge::storage::encode_config_branch_selections(reset));
    ASSERT_TRUE(newer.document);
    EXPECT_FALSE(published.checkpoint()->matches_metadata(current, *newer.document));
    EXPECT_THROW(lineage::Reader(root.path, operation), std::runtime_error);
    EXPECT_NO_THROW(published.check(operation));

    const auto bank = root.path / lineage::banks.at(0);
    std::filesystem::rename(bank, root.path / lineage::banks.at(1));
    file_test::put(bank, bytes);
    EXPECT_THROW(published.check(operation), std::runtime_error);
}

TEST(RaucLineageCheckpoint, ContextOnlyRecoveryRequiresTheOriginalSelectionAndExactPendingJob) {
    namespace writer = sbk::edge::rauc_config_branch_writer;
    using namespace sbk::edge::update;
    const LineageFixture fixture;
    const auto verified = LineageFixture::verify(fixture.payload);
    const auto selected = sbk::edge::storage::parse_config_branch_selections(fixture.payload.selection);
    ASSERT_TRUE(selected.document);
    auto target = fixture.selection.slots.front();
    target.install_generation = 6;
    target.release_sha256 = digest('a');
    target.install_operation_id = target.job_id = file_test::identifier(16);
    auto context = fixture.context;
    ++context.revision;
    context.slots.front() = LineageFixture::lineage_for(target);
    RootConfigPublicationResult metadata;
    metadata.phase = RootConfigPublicationPhase::incomplete;
    metadata.context = std::make_shared<const sbk::edge::storage::ConfigInstallContext>(context);
    metadata.selection = selected.document;
    const RootConfigJobObservation exact{{"slot-b", fixture.context.revision, fixture.selection.revision, target},
        RootConfigJobPhase::context_published};
    EXPECT_TRUE(writer::matches_checkpoint_metadata(verified, metadata, &exact));
    EXPECT_FALSE(writer::matches_checkpoint_metadata(verified, metadata));
    auto wrong = exact;
    wrong.phase = RootConfigJobPhase::reserved;
    EXPECT_FALSE(writer::matches_checkpoint_metadata(verified, metadata, &wrong));
    wrong = exact;
    wrong.request.target.release_sha256 = digest('c');
    EXPECT_FALSE(writer::matches_checkpoint_metadata(verified, metadata, &wrong));
    wrong = exact;
    ++wrong.request.target.reset_generation;
    EXPECT_FALSE(writer::matches_checkpoint_metadata(verified, metadata, &wrong));
    wrong = exact;
    --wrong.request.context_revision;
    EXPECT_FALSE(writer::matches_checkpoint_metadata(verified, metadata, &wrong));
    context.slots.back().release_sha256 = digest('e');
    metadata.context = std::make_shared<const sbk::edge::storage::ConfigInstallContext>(context);
    EXPECT_FALSE(writer::matches_checkpoint_metadata(verified, metadata, &exact));
}

TEST(RaucLineageCheckpoint, HeadCommitResumesAfterProcessExitAtEveryDurabilityStep) {
    using lineage::CommitStep;
    const LineageFixture initial;
    const LineageFixture successor(6);
    sbk::edge::boot_effect_lab::Clock clock;
    for (const auto step : {CommitStep::bank_synced, CommitStep::head_staged, CommitStep::head_renamed, CommitStep::directory_synced}) {
        SCOPED_TRACE(static_cast<unsigned>(step));
        file_test::TempRoot root;
        ASSERT_TRUE(file_test::files(root.path));
        lineage::Writer::prepare_capacity(root.path, {}, sbk::edge::boot_effect_lab::window(clock));
        const auto first = lineage::Writer::publish(root.path, {}, initial.payload, sbk::edge::boot_effect_lab::window(clock));
        ASSERT_TRUE(first.changed);
        ASSERT_EQ(first.head.bank, 0U);
        lineage::Writer::prepare_capacity(root.path, first.head, sbk::edge::boot_effect_lab::window(clock));
        auto payload = successor.payload;
        payload.revision = 2;
        payload.previous_sha256 = first.head.sha256;

        const auto child = ::fork();
        ASSERT_GE(child, 0);
        if (child == 0) {
            try {
                (void)lineage::Writer::publish(root.path, first.head, payload, sbk::edge::boot_effect_lab::window(clock),
                    [step](CommitStep phase) { if (step == phase) { ::_exit(86); } });
            } catch (...) { ::_exit(87); }
            ::_exit(88);
        }
        int status{};
        pid_t reaped{};
        do { reaped = ::waitpid(child, &status, 0); } while (reaped < 0 && errno == EINTR);
        ASSERT_EQ(reaped, child);
        ASSERT_TRUE(WIFEXITED(status));
        ASSERT_EQ(WEXITSTATUS(status), 86);

        const bool before_commit = step == CommitStep::bank_synced || step == CommitStep::head_staged;
        {
            const lineage::Reader replay(root.path, sbk::edge::boot_effect_lab::window(clock));
            ASSERT_TRUE(replay.checkpoint());
            EXPECT_EQ(replay.checkpoint()->generation, before_commit ? 5U : 6U);
            EXPECT_EQ(replay.checkpoint()->revision, before_commit ? 1U : 2U);
        }
        const auto resumed = lineage::Writer::publish(root.path, first.head, payload, sbk::edge::boot_effect_lab::window(clock));
        EXPECT_EQ(resumed.changed, before_commit);
        EXPECT_EQ(resumed.head, (lineage::Head{1, 2, install::record::sha(lineage::encode(payload))}));
        EXPECT_EQ(file_test::get(root.path / lineage::banks.at(0)), lineage::encode(initial.payload));
        EXPECT_FALSE(std::filesystem::exists(root.path / "active.next"));
        EXPECT_THROW(lineage::Writer::publish(root.path, {}, payload, sbk::edge::boot_effect_lab::window(clock)), std::runtime_error);
        EXPECT_THROW(lineage::Writer::publish(root.path, first.head, initial.payload, sbk::edge::boot_effect_lab::window(clock)),
            std::runtime_error);
    }
}

TEST(RaucLineageCheckpoint, FirstPublishRejectsSameBytesOnAReplacedBankBeforeTheHeadMoves) {
    const LineageFixture first;
    file_test::TempRoot root, backup;
    ASSERT_TRUE(file_test::files(root.path));
    sbk::edge::boot_effect_lab::Clock clock;
    lineage::Writer::prepare_capacity(root.path, {}, sbk::edge::boot_effect_lab::window(clock));
    const auto bank = root.path / lineage::banks.at(0);
    EXPECT_THROW(lineage::Writer::publish(root.path, {}, first.payload, sbk::edge::boot_effect_lab::window(clock),
        [&](lineage::CommitStep step) {
            if (step == lineage::CommitStep::head_staged) {
                std::filesystem::rename(bank, backup.path / bank.filename());
                file_test::put(bank, lineage::encode(first.payload));
            }
        }), std::runtime_error);
    {
        const lineage::Reader replay(root.path, sbk::edge::boot_effect_lab::window(clock));
        EXPECT_FALSE(replay.checkpoint());
    }
    lineage::Writer::prepare_capacity(root.path, {}, sbk::edge::boot_effect_lab::window(clock));
    const auto published = lineage::Writer::publish(root.path, {}, first.payload, sbk::edge::boot_effect_lab::window(clock));
    EXPECT_TRUE(published.changed);
    const auto retried = lineage::Writer::publish(root.path, {}, first.payload, sbk::edge::boot_effect_lab::window(clock));
    EXPECT_FALSE(retried.changed);
    EXPECT_EQ(retried.head, published.head);
}

TEST(RaucLineageCheckpoint, PublishRequiresBothPreparedInodesBeforeWritingTheBank) {
    const LineageFixture first;
    file_test::TempRoot root;
    ASSERT_TRUE(file_test::files(root.path));
    sbk::edge::boot_effect_lab::Clock clock;
    const auto bank = root.path / lineage::banks.at(0);
    const auto stage = root.path / lineage::staged_head_file;
    const auto publish = [&] {
        return lineage::Writer::publish(root.path, {}, first.payload, sbk::edge::boot_effect_lab::window(clock));
    };
    EXPECT_THROW(publish(), std::runtime_error);
    EXPECT_FALSE(std::filesystem::exists(bank));
    lineage::Writer::prepare_capacity(root.path, {}, sbk::edge::boot_effect_lab::window(clock));
    struct stat bank_before{}, bank_after{}, head_before{}, head_after{};
    ASSERT_EQ(::stat(bank.c_str(), &bank_before), 0);
    ASSERT_EQ(static_cast<std::uint64_t>(bank_before.st_size), lineage::maximum_bytes);
    const auto untouched = file_test::get(bank);
    const auto sparse = ::open(stage.c_str(), O_WRONLY | O_TRUNC | O_NOFOLLOW | O_CLOEXEC);
    ASSERT_GE(sparse, 0);
    EXPECT_EQ(::ftruncate(sparse, static_cast<off_t>(lineage::maximum_head_bytes)), 0);
    EXPECT_EQ(::fsync(sparse), 0);
    ASSERT_EQ(::close(sparse), 0);
    EXPECT_THROW(publish(), std::runtime_error);
    EXPECT_EQ(file_test::get(bank), untouched);
    EXPECT_FALSE(std::filesystem::exists(root.path / lineage::active_file));
    lineage::Writer::prepare_capacity(root.path, {}, sbk::edge::boot_effect_lab::window(clock));
    ASSERT_EQ(::stat(stage.c_str(), &head_before), 0);
    const auto committed = publish();
    EXPECT_TRUE(committed.changed);
    ASSERT_EQ(::stat(bank.c_str(), &bank_after), 0);
    ASSERT_EQ(::stat((root.path / lineage::active_file).c_str(), &head_after), 0);
    EXPECT_EQ(bank_after.st_ino, bank_before.st_ino);
    EXPECT_EQ(head_after.st_ino, head_before.st_ino);
    EXPECT_EQ(file_test::get(bank), lineage::encode(first.payload));
    EXPECT_EQ(file_test::get(root.path / lineage::active_file), lineage::encode_head(committed.head));
}

TEST(RaucLineageCheckpoint, LockedWriterRechecksBeforeCommitAndRefreshesTheSameReader) {
    const LineageFixture first;
    file_test::TempRoot root;
    ASSERT_TRUE(file_test::files(root.path));
    sbk::edge::boot_effect_lab::Clock clock;
    const auto operation=sbk::edge::boot_effect_lab::window(clock);
    {
        lineage::Reader locked(root.path,operation);
        lineage::Writer::prepare_capacity(locked,{},operation);
        EXPECT_FALSE(locked.head());
        EXPECT_THROW(lineage::Writer::publish(locked,{},first.payload,operation,[&](lineage::CommitStep step) {
            if (step==lineage::CommitStep::head_staged) {
                EXPECT_THROW(lineage::Reader(root.path,operation),std::runtime_error);
                throw std::runtime_error("changed retained boot policy");
            }
        }),std::runtime_error);
    }
    EXPECT_FALSE(std::filesystem::exists(root.path/lineage::active_file));
    lineage::Reader resumed(root.path,operation);
    const auto committed=lineage::Writer::publish(resumed,{},first.payload,operation);
    EXPECT_TRUE(committed.changed);
    EXPECT_EQ(resumed.head(),committed.head);
    ASSERT_TRUE(resumed.checkpoint());
    EXPECT_EQ(resumed.checkpoint()->generation,first.payload.generation);
    EXPECT_NO_THROW(resumed.check(operation));
    EXPECT_THROW(lineage::Reader(root.path,operation),std::runtime_error);
    EXPECT_FALSE(lineage::Writer::confirm(resumed,committed.head.sha256,operation).changed);
}

TEST(RaucLineageCheckpoint, MaintenancePolicyBindsBothSlotsAndTheirSharedCheckpointRoot) {
    namespace retention=sbk::edge::rauc_config_retention;
    using namespace sbk::edge::update;
    const install::Json publication{{"root","/state/checkpoint"},{"proposal_sha256",digest('a')},
        {"boot_policies",{{{"slot","slot-a"},{"policy","/state/boot-a.json"}},
                          {{"slot","slot-b"},{"policy","/state/boot-b.json"}}}}};
    const auto request=retention::checkpoint_publication(publication);
    EXPECT_EQ(request.sha256,digest('a'));
    EXPECT_EQ(request.boot_policies.at("slot-b"),"/state/boot-b.json");
    auto duplicate=publication;
    duplicate["boot_policies"][1]["slot"]="slot-a";
    EXPECT_THROW(retention::checkpoint_publication(duplicate),std::runtime_error);

    const install::Json metadata{{"context_root","/state/context"},{"selection_root","/state/selection"},
        {"jobs_root","/state/meta"},{"reservation_id",file_test::identifier(1)}};
    const install::Json records{{"root","/state/records"},{"reservation_id",file_test::identifier(2)},
        {"generic_count",13},{"lineage_checkpoint",request.root.string()}};
    install::Json health{{"format","sbk.edge.qemu.health-owner"},{"version",6},{"catalog",{}},{"identity",{}},
        {"cow_job",{{"plan_path","/state/plan.json"},{"metadata",metadata},{"records",records}}}};
    auto& boot_records=health["cow_job"]["records"];
    auto& boot_metadata=health["cow_job"]["metadata"];
    boot_records["reservation_id"]=file_test::identifier(3);
    boot_metadata["reservation_id"]=file_test::identifier(4);
    EXPECT_EQ(retention::require_checkpoint_health_inputs(health,metadata,records,file_test::identifier(4),file_test::identifier(3)),
        "/state/plan.json");
    boot_records["lineage_checkpoint"]="/state/different";
    EXPECT_THROW(retention::require_checkpoint_health_inputs(health,metadata,records,file_test::identifier(4),file_test::identifier(3)),
        std::runtime_error);
    boot_records["lineage_checkpoint"]=request.root.string();
    EXPECT_THROW(retention::require_checkpoint_health_inputs(health,metadata,records,file_test::identifier(4),file_test::identifier(2)),
        std::runtime_error);

    RootJobRecordInventory actual;
    for (std::uint64_t generation:{1U,2U,3U}) {
        RootJobRecordScope scope;
        scope.generation=generation;
        actual.jobs.push_back({{},scope,0});
    }
    EXPECT_TRUE(retention::complete_v1_prefix(actual,2));
    actual.jobs.erase(actual.jobs.begin());
    EXPECT_FALSE(retention::complete_v1_prefix(actual,2));
}

TEST(RaucLineageCheckpoint, ProposalStopsBeforeBothSelectedSlotsAndNeedsExactRetainedWitnesses) {
    const LineageFixture fixture;
    auto context = fixture.context;
    auto selections = fixture.selection;
    context.revision = selections.revision = 7;
    auto records = fixture.payload.witnesses;
    auto older = intent_for(Slot::b);
    older.generation = 6;
    older.job = file_test::identifier(18);
    older.release_sha256 = digest('a');
    auto newer = intent_for(Slot::a);
    newer.generation = 7;
    newer.job = file_test::identifier(19);
    newer.release_sha256 = digest('b');
    const std::array retained{older, newer};
    for (std::size_t i = 0; i < retained.size(); ++i) {
        const auto& intent = retained.at(i);
        auto& slot = selections.slots.at(i);
        slot.install_generation = intent.generation;
        slot.release_sha256 = intent.release_sha256;
        slot.install_operation_id = slot.job_id = intent.job;
        context.slots.at(i) = LineageFixture::lineage_for(slot);
        records.emplace(journal::Leaf{intent.generation, journal::Kind::intent}.name(), install::encode_intent(intent));
    }
    const auto selection = sbk::edge::storage::parse_config_branch_selections(*sbk::edge::storage::encode_config_branch_selections(selections));
    ASSERT_TRUE(selection.document);
    const auto proposed = lineage::plan_payload(records, context, *selection.document, {});
    ASSERT_TRUE(proposed);
    EXPECT_EQ(proposed->generation, 5U);
    EXPECT_EQ(proposed->revision, 1U);
    EXPECT_EQ(proposed->last_good_sha256, fixture.payload.last_good_sha256);
    EXPECT_EQ(proposed->witnesses, fixture.payload.witnesses);
    const auto active = LineageFixture::verify(*proposed);
    EXPECT_FALSE(lineage::plan_payload(records, context, *selection.document, active));
    const auto keep_name = journal::Leaf{6, journal::Kind::intent}.name();
    records.at(keep_name) = install::encode_intent(newer);
    EXPECT_THROW(lineage::plan_payload(records, context, *selection.document, {}), std::runtime_error);
    records.at(keep_name) = install::encode_intent(older);
    records.erase("healthy-" + fixture.health.operation + "-receipt.json");
    EXPECT_THROW(lineage::plan_payload(records, context, *selection.document, {}), std::runtime_error);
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

namespace health_checkpoint=sbk::edge::rauc_health_checkpoint;
health_checkpoint::Payload health_checkpoint_payload(const ActivationFixture& installed,const HealthFixture& health,
        std::uint32_t health_revision=1,std::string previous_good={},std::uint64_t revision=1,std::string previous_checkpoint={}){
    const auto disabled=disarm::bind(installed.installed,std::string(32,'c'),digest('e'),installed.installed.nor_before);
    const auto disabled_bytes=disarm::encode(disabled);
    const auto disabled_receipt=disarm::observe(disabled_bytes,disabled.boot,disabled.source,disabled.after,true,false);
    const auto activated=activation::observe(health.activation_intent,installed.intent.boot,installed.installed.source,
        installed.intent.after,true,false);
    if(!disabled_receipt||!activated){throw std::logic_error("checkpoint fixture terminal installation");}
    const auto receipt=health_plan::expected_receipt(health.health_intent);
    auto proof=health.evidence();proof.health_receipt=receipt;
    const auto completed=good::make(proof,health.running,health.nor,health_revision,std::move(previous_good));
    const auto before=nor::health_preimage_stamp(health.before_sector,{health.running});
    const auto plan=health_plan::make(health.evidence(),health.running,before,health.nor,health_revision,completed.previous_sha256);
    const auto generation=installed.installed.generation;
    health_checkpoint::Payload out{revision,generation,health_revision,std::move(previous_checkpoint),
        install::record::sha(health.install_intent),install::record::sha(good::encode(completed)),{}};
    auto& rows=out.witnesses;
    rows.emplace(journal::Leaf{generation,journal::Kind::disarm_intent}.name(),disabled_bytes);
    rows.emplace(journal::Leaf{generation,journal::Kind::disarm_receipt}.name(),disarm::encode(*disabled_receipt));
    rows.emplace(journal::Leaf{generation,journal::Kind::intent}.name(),health.install_intent);
    rows.emplace(journal::Leaf{generation,journal::Kind::receipt}.name(),health.install_receipt);
    rows.emplace(journal::Leaf{generation,journal::Kind::activation_intent}.name(),health.activation_intent);
    rows.emplace(journal::Leaf{generation,journal::Kind::activation_receipt}.name(),activation::encode(*activated));
    auto boot=health.boot;std::erase(boot,'-');
    const auto context=install::Json::parse(health.health_intent).at("context");
    rows.emplace("health-admission-"+boot+".json",install::Json{{"format","sbk.edge.native-health-admission"},{"version",1},
        {"native_sha256",context.at("native_admission_sha256")},{"admission",context.at("admission")}}.dump());
    rows.emplace("healthy-"+health.operation+"-intent.json",health.health_intent);
    rows.emplace("healthy-"+health.operation+"-receipt.json",receipt);
    rows.emplace("health-plan-"+health.operation+".json",health_plan::encode(plan));
    rows.emplace(health_checkpoint::good_name(generation,health_revision),good::encode(completed));
    return out;
}
health_checkpoint::Verified read_health_checkpoint(const health_checkpoint::Payload& payload,const install::Intent& expected){
    const auto bytes=health_checkpoint::encode(payload);
    return health_checkpoint::verify(bytes,{payload.revision,install::record::sha(bytes)},expected);
}

TEST(RaucLineageCheckpoint, RollingRetirementPublishesOnlyWithLiveAuthorizationAndReopensEachCut) {
    namespace storage = sbk::edge::storage;
    using lineage::CommitStep;
    const ActivationFixture activated(Slot::b, 2);
    const HealthFixture healthy(activated, Slot::a, 3, 5);
    const auto health = health_checkpoint_payload(activated, healthy);
    const auto frontier = read_health_checkpoint(health, activated.installed);
    const auto id = [](unsigned number) { return file_test::identifier(number); };
    const auto digest_bytes = lineage::retirement_digest(digest('a'));
    const auto reservation = [&](unsigned generation, const std::string& job) {
        const auto offset = 10U * generation;
        return lineage::RetiredReservation{generation, job, id(offset + 32), id(offset + 33),
            {{1,offset+1},{1,offset+2},{1,offset+3},{1,offset+4},{1,offset+5},digest_bytes,digest_bytes},
            {{1,offset+6},{1,offset+7},{1,offset+8},{1,offset+9},digest('b')}};
    };
    const auto archive = [&](const char* slot, unsigned generation, const std::string& job) {
        return lineage::RetiredArchive{generation, slot, digest('c'), job, job, digest('d'), id(20+generation), digest('e'),
            4096, {2,1}, {2,2}, {2,3}, {2,4}, {2,5}, {2,6}, {2,7}, {2,8}};
    };
    LineageFixture metadata(2);
    const auto select_pair = [&](unsigned a, unsigned b) {
        metadata.context.revision = metadata.selection.revision = a + 1;
        for (auto& slot : metadata.selection.slots) {
            const auto generation = slot.slot == "slot-a" ? a : b;
            slot.install_generation = generation;
            slot.job_id = slot.install_operation_id = generation == 2 ? activated.installed.job : id(60+generation);
        }
        for (std::size_t index = 0; index < metadata.context.slots.size(); ++index) {
            metadata.context.slots[index] = LineageFixture::lineage_for(metadata.selection.slots[index]);
        }
        return lineage::Payload{1, 0, {}, {}, *storage::encode_config_install_context(metadata.context),
            *storage::encode_config_branch_selections(metadata.selection), {}};
    };
    auto factory = select_pair(2, 1);
    factory.retirement = lineage::RetirementPlan{0, {}, {archive("slot-a", 0, {}), archive("slot-b", 0, {})}};
    auto rolling = select_pair(4, 3);
    rolling.revision = rolling.generation = 2;
    rolling.health_checkpoint = health_checkpoint::encode(health);
    rolling.last_good_sha256 = health.last_good_sha256;
    rolling.retirement = lineage::RetirementPlan{0,
        {reservation(1, id(61)), reservation(2, activated.installed.job)},
        {archive("slot-a", 2, activated.installed.job), archive("slot-b", 1, id(61))}};

    sbk::edge::boot_effect_lab::Clock clock;
    for (const auto interrupted : {CommitStep::bank_synced, CommitStep::head_staged,
                                  CommitStep::head_renamed, CommitStep::directory_synced}) {
        SCOPED_TRACE(static_cast<unsigned>(interrupted));
        file_test::TempRoot root;
        ASSERT_TRUE(file_test::files(root.path));
        const auto operation = sbk::edge::boot_effect_lab::window(clock);
        lineage::Writer::prepare_capacity(root.path, {}, operation);
        const auto predecessor = lineage::Writer::publish(root.path, {}, factory, operation).head;
        rolling.previous_sha256 = predecessor.sha256;
        lineage::Writer::prepare_capacity(root.path, predecessor, operation);

        {
            lineage::Reader reader(root.path, operation);
            EXPECT_THROW(lineage::Writer::publish(reader, predecessor, rolling, operation), std::runtime_error);
            EXPECT_THROW(lineage::Writer::publish_rolling_retirement(reader, predecessor, rolling, frontier, operation,
                [] { throw std::runtime_error("revoked"); }), std::runtime_error);
            EXPECT_EQ(file_test::get(root.path / lineage::active_file), lineage::encode_head(predecessor));
        }
        if(interrupted==CommitStep::head_staged){
            lineage::Reader reader(root.path, operation);
            std::stop_source stop;
            const auto cancellable=sbk::edge::boot_effect_lab::window(clock,stop.get_token());
            EXPECT_THROW(lineage::Writer::publish_rolling_retirement(reader,predecessor,rolling,frontier,cancellable,
                [] {},[&](CommitStep step){ if(step==CommitStep::head_staged){stop.request_stop();} }),std::runtime_error);
            EXPECT_EQ(file_test::get(root.path / lineage::active_file),lineage::encode_head(predecessor));
        }
        const auto child = ::fork();
        ASSERT_GE(child, 0);
        if (child == 0) {
            try {
                lineage::Reader reader(root.path, operation);
                (void)lineage::Writer::publish_rolling_retirement(reader, predecessor, rolling, frontier, operation, [] {},
                    [&](CommitStep step) { if (step == interrupted) { ::_exit(86); } });
            } catch (...) { ::_exit(87); }
            ::_exit(88);
        }
        int status{};
        pid_t reaped{};
        do { reaped = ::waitpid(child, &status, 0); } while (reaped < 0 && errno == EINTR);
        ASSERT_EQ(reaped, child);
        ASSERT_TRUE(WIFEXITED(status));
        ASSERT_EQ(WEXITSTATUS(status), 86);

        const bool before_exchange = interrupted == CommitStep::bank_synced || interrupted == CommitStep::head_staged;
        lineage::Reader reopened(root.path, operation);
        ASSERT_TRUE(reopened.checkpoint());
        EXPECT_EQ(reopened.checkpoint()->format_version, before_exchange ? 2U : 3U);
        const auto resumed = lineage::Writer::publish_rolling_retirement(reopened, predecessor, rolling, frontier,
            operation, [] {});
        EXPECT_EQ(resumed.changed, before_exchange);
        EXPECT_EQ(resumed.head.sha256, install::record::sha(lineage::encode(rolling)));
        EXPECT_EQ(file_test::get(root.path / lineage::staged_head_file), lineage::encode_head(predecessor));
        EXPECT_EQ(reopened.checkpoint()->boundary.state().latest_good->bytes, frontier.last_good_bytes());
    }
}

TEST(RaucLineageCheckpoint, ReopensRollingRevisionTwoAndChecksTheNextGeneration) {
    LineageFixture fixture;
    const auto first = health_checkpoint_payload(fixture.installed, fixture.health);
    HealthFixture second(fixture.installed, fixture.health.running, 4, 5);
    auto trial = slots::variables(fixture.health.sector);
    trial.at("BOOT_B_LEFT") = "2";
    rebase_health(second, trial);
    const auto frontier = health_checkpoint_payload(fixture.installed, second, 2, first.last_good_sha256, 2,
        install::record::sha(health_checkpoint::encode(first)));
    fixture.health = second;
    auto payload = fixture.payload;
    payload.revision = 2;
    payload.previous_sha256 = digest('a');
    payload.last_good_sha256 = frontier.last_good_sha256;
    payload.witnesses.clear();
    payload.health_checkpoint = health_checkpoint::encode(frontier);
    payload.retirement = lineage::RetirementPlan{4, {{5, fixture.installed.installed.job, file_test::identifier(19),
        file_test::identifier(20), {{1, 1}, {1, 2}, {1, 3}, {1, 4}, {1, 5},
            lineage::retirement_digest(digest('c')), lineage::retirement_digest(digest('d'))},
        {{1, 6}, {1, 7}, {1, 8}, {1, 9}, digest('b')}}}, {}};
    auto covers_selected_slot = payload;
    EXPECT_THROW(LineageFixture::verify(covers_selected_slot), std::runtime_error);
    fixture.selection.revision = fixture.context.revision = 7;
    for (std::size_t i = 0; i < fixture.selection.slots.size(); ++i) {
        auto& slot = fixture.selection.slots[i];
        slot.install_generation = 6 + i;
        slot.install_operation_id = slot.job_id = file_test::identifier(21U + static_cast<unsigned>(i));
        fixture.context.slots[i] = LineageFixture::lineage_for(slot);
    }
    payload.context = *sbk::edge::storage::encode_config_install_context(fixture.context);
    payload.selection = *sbk::edge::storage::encode_config_branch_selections(fixture.selection);
    auto history = frontier.witnesses;
    for (const auto& slot : fixture.context.slots) {
        auto installed = intent_for(Slot::b);
        installed.generation = static_cast<std::uint32_t>(slot.generation);
        ASSERT_TRUE(slot.job_id.has_value());
        installed.job = *slot.job_id;
        installed.release_sha256 = slot.release_sha256;
        history.emplace(journal::Leaf{installed.generation, journal::Kind::intent}.name(), install::encode_intent(installed));
    }
    const auto selected = sbk::edge::storage::parse_config_branch_selections(payload.selection).document;
    ASSERT_TRUE(selected);
    const auto frontier_proof = read_health_checkpoint(frontier, fixture.installed.installed);
    const auto proposal = lineage::plan_payload(history, fixture.context, *selected, {}, &frontier_proof);
    ASSERT_TRUE(proposal && proposal->health_checkpoint);
    EXPECT_EQ(proposal->generation, payload.generation);
    EXPECT_EQ(proposal->last_good_sha256, payload.last_good_sha256);
    EXPECT_EQ(proposal->health_checkpoint, payload.health_checkpoint);
    history.erase(health_checkpoint::good_name(frontier.generation, frontier.health_revision));
    EXPECT_THROW(lineage::plan_payload(history, fixture.context, *selected, {}, &frontier_proof), std::runtime_error);

    file_test::TempRoot root;
    ASSERT_TRUE(file_test::files(root.path));
    const auto bytes = lineage::encode(payload);
    const lineage::Head marker{0, payload.revision, install::record::sha(bytes)};
    file_test::put(root.path / lineage::banks[0], bytes);
    file_test::put(root.path / lineage::active_file, lineage::encode_head(marker));
    sbk::edge::boot_effect_lab::Clock clock;
    const auto operation = sbk::edge::boot_effect_lab::window(clock);
    lineage::Reader reader(root.path, operation);
    const auto view = reader.checked_view();
    ASSERT_TRUE(view && view->boundary.state().latest_good);
    EXPECT_EQ(view->version, 3U);
    EXPECT_EQ(view->boundary.state().latest_good->value.revision, 2U);
    EXPECT_EQ(reader.checkpoint()->witnesses, frontier.witnesses);
    EXPECT_THROW(lineage::Writer::publish(reader, marker, payload, operation), std::runtime_error);

    auto next = intent_for(second.running);
    next.generation = 6;
    next.boot = second.boot;
    next.job = file_test::identifier(21);
    const auto& predecessor = view->boundary.state().latest_good->value;
    next.source_sha256 = predecessor.source_sha256;
    next.target_before_sha256 = predecessor.other_sha256;
    next.candidate_sha256 = digest('f');
    const slots::SlotRoles roles{second.running};
    auto disabled = slots::variables(second.sector);
    disabled.at(roles.target().counter) = "0";
    next.nor_before = nor::stamp(seal_state(disabled), roles);
    const auto replay = [&](std::string_view digest) {
        const auto records = fixture.successor(next, std::string(digest));
        journal::HistoryIndex index(journal::DisarmPolicy::required, journal::FallbackPolicy::supported);
        for (const auto& [name, contents] : records) { (void)contents; index.add(name); }
        return index.verify_after_checkpoint(view->boundary, [&](const std::string& name) -> const std::string& { return records.at(name); });
    };
    const auto successor = replay(payload.last_good_sha256);
    ASSERT_TRUE(successor.latest && successor.previous_good);
    EXPECT_EQ(successor.latest->intent, next);
    EXPECT_EQ(successor.previous_good->value, predecessor);
    EXPECT_THROW(replay(first.last_good_sha256), std::runtime_error);

    auto wrong_last_good = payload;
    wrong_last_good.last_good_sha256 = first.last_good_sha256;
    EXPECT_THROW(LineageFixture::verify(wrong_last_good), std::runtime_error);
    auto incomplete = frontier;
    incomplete.witnesses.erase("health-plan-" + second.operation + ".json");
    auto broken = payload;
    broken.health_checkpoint = health_checkpoint::encode(incomplete);
    EXPECT_THROW(LineageFixture::verify(broken), std::exception);
}

namespace health_store=sbk::edge::rauc_health_checkpoint_store;
class HealthStoreIo:public sbk::edge::platform::linux::LinuxFileIo {
public:
    unsigned allocations{},creates{},truncates{},attempt_writes{},bank_reads{};
    bool deny_allocation{},partial_write{},fail_directory_sync{};
    std::function<void(bool)> after_sync;
    std::function<void()> after_bank_read;
    int allocate(int fd,std::uint64_t bytes) override{++allocations;if(deny_allocation){errno=ENOSPC;return -1;}return LinuxFileIo::allocate(fd,bytes);}
    int create_reserved(int directory,const char* name) override{++creates;if(deny_allocation){errno=ENOSPC;return -1;}return LinuxFileIo::create_reserved(directory,name);}
    int truncate(int fd,std::uint64_t bytes) override{++truncates;return LinuxFileIo::truncate(fd,bytes);}
    std::ptrdiff_t read(int fd, char* bytes, std::size_t count) override {
        struct stat info{};
        const bool bank = ::fstat(fd, &info) == 0 &&
            (info.st_size == static_cast<off_t>(health_store::bank_bytes) ||
                info.st_size == static_cast<off_t>(sbk::edge::rauc_health_window::Store::bank_bytes));
        if (bank && ::lseek(fd, 0, SEEK_CUR) == 0) { ++bank_reads; }
        const auto read = LinuxFileIo::read(fd, bytes, count);
        if (bank && read > 0 && after_bank_read && ::lseek(fd, 0, SEEK_CUR) == info.st_size) { after_bank_read(); }
        return read;
    }
    std::ptrdiff_t write(int fd,const char* bytes,std::size_t count) override{
        if(partial_write){if(attempt_writes++==0){return LinuxFileIo::write(fd,bytes,std::min<std::size_t>(count,17));}errno=EIO;return -1;}
        return LinuxFileIo::write(fd,bytes,count);
    }
    int sync(int fd) override{
        struct stat info{};if(::fstat(fd,&info)){return -1;}
        const bool directory = S_ISDIR(info.st_mode);
        if(fail_directory_sync&&directory){fail_directory_sync=false;errno=EIO;return -1;}
        const int result = LinuxFileIo::sync(fd);
        if (result == 0 && after_sync) { after_sync(directory); }
        return result;
    }
};
class RaucHealthCheckpointStore:public ::testing::Test {
protected:
    file_test::TempRoot root;
    ActivationFixture installed;
    HealthFixture first{installed,Slot::b,33,5},second{installed,Slot::b,34,5};
    sbk::edge::boot_effect_lab::Clock clock;
    std::shared_ptr<HealthStoreIo> io=std::make_shared<HealthStoreIo>();
    void SetUp() override{file_test::files(root.path).reset();auto state=slots::variables(first.sector);state.at("BOOT_B_LEFT")="2";rebase_health(second,state);}
    auto window(){return sbk::edge::boot_effect_lab::window(clock);}
    auto create(){return health_store::Store::create(root.path,installed.installed,window(),io);}
    auto reopen(){return std::make_unique<health_store::Store>(root.path,installed.installed,window(),io);}
    auto initial(){return health_checkpoint_payload(installed,first);}
    auto successor(const health_store::Store& store){return health_checkpoint_payload(installed,second,2,
        store.selected(sbk::edge::boot_effect_lab::window(clock))->payload().last_good_sha256,2,store.head()->sha256);}
    static auto identities(const std::vector<sbk::edge::platform::FileEntry>& files){
        std::set<std::pair<std::uint64_t,std::uint64_t>> result;
        for(const auto& file:files){result.emplace(file.identity.device,file.identity.inode);}return result;
    }
};
TEST_F(RaucHealthCheckpointStore, TwelveCommitsAndReopensKeepSixNamesOriginalInodesAndExtentsWithoutAllocation){
    auto store=create();const auto original=identities(store->inventory(window()));
    const auto allocations=io->allocations,creates=io->creates,truncates=io->truncates;
    io->deny_allocation=true;
    std::string sector,previous_good,previous_checkpoint;
    for(unsigned revision=1;revision<=12;++revision){
        HealthFixture health(installed,Slot::b,static_cast<unsigned char>(revision+32U),5);
        if(!sector.empty()){auto state=slots::variables(sector);state.at("BOOT_B_LEFT")="2";rebase_health(health,state);}
        const auto payload=health_checkpoint_payload(installed,health,revision,previous_good,revision,previous_checkpoint);
        const auto result=store->publish(store->head(),payload,window());EXPECT_TRUE(result.changed);
        EXPECT_EQ(result.head.bank,(revision-1U)%2U);
        previous_good=store->selected(window())->payload().last_good_sha256;previous_checkpoint=result.head.sha256;sector=health.sector;
        EXPECT_EQ(identities(store->inventory(window())),original);store.reset();store=reopen();
        ASSERT_TRUE(store->head());EXPECT_EQ(store->head()->revision,revision);
        EXPECT_EQ(store->selected(window())->frontier().boot,health.boot);
    }
    EXPECT_EQ(io->allocations,allocations);EXPECT_EQ(io->creates,creates);EXPECT_EQ(io->truncates,truncates);
    EXPECT_EQ(std::distance(std::filesystem::directory_iterator(root.path),std::filesystem::directory_iterator{}),6);
    file_test::TempRoot journal_root;file_test::files(journal_root.path).reset();
    journal::Fd directory(::open(journal_root.path.c_str(),O_RDONLY|O_DIRECTORY|O_CLOEXEC));
    journal::Fd lease(::openat(directory.get(),"owner.lock",O_RDWR|O_CLOEXEC));ASSERT_GE(lease.get(),0);
    ASSERT_EQ(::flock(lease.get(),LOCK_EX|LOCK_NB),0);
    const auto selected=store->selected(window());
    auto view=std::make_shared<health_checkpoint::ReadOnlyView>(directory.get(),lease.get(),selected,::geteuid(),::getegid());
    const journal::Journal history(directory.get(),lease.get(),journal::DisarmPolicy::required,::geteuid(),::getegid(),{},
        journal::FallbackPolicy::supported,view);
    EXPECT_EQ(history.latest_good()->bytes,selected->last_good_bytes());
    const auto source=generation_source::capture_sector(directory.get(),lease.get(),selected->frontier().boot,Slot::b,sector,
        ::geteuid(),::getegid(),view);
    EXPECT_EQ(source.installed,installed.installed);
}
class RaucHealthCheckpointStoreCut:public RaucHealthCheckpointStore,public ::testing::WithParamInterface<health_store::CommitStep>{};
TEST_P(RaucHealthCheckpointStoreCut, FirstAndNextCommitRecoverAfterProcessExitWithoutSelectingStagedHead){
    for(const bool already_committed:{false,true}){
        file_test::TempRoot transaction;file_test::files(transaction.path).reset();
        auto store=health_store::Store::create(transaction.path,installed.installed,window());
        auto payload=initial();std::optional<health_store::Head> expected;
        if(already_committed){(void)store->publish({},payload,window());expected=store->head();payload=successor(*store);}
        const auto original=identities(store->inventory(window()));store.reset();
        const auto child=::fork();ASSERT_GE(child,0);
        if(child==0){
            try{health_store::Store opened(transaction.path,installed.installed,window());
                (void)opened.publish(expected,payload,window(),[step=GetParam()](health_store::CommitStep phase){if(phase==step){::_exit(86);}});
            }catch(...){::_exit(87);}::_exit(88);
        }
        int status{};pid_t waited{};do{waited=::waitpid(child,&status,0);}while(waited<0&&errno==EINTR);
        ASSERT_EQ(waited,child);ASSERT_TRUE(WIFEXITED(status));ASSERT_EQ(WEXITSTATUS(status),86);
        store=std::make_unique<health_store::Store>(transaction.path,installed.installed,window());
        const bool selected=GetParam()==health_store::CommitStep::head_exchanged||GetParam()==health_store::CommitStep::directory_synced;
        if(selected){ASSERT_TRUE(store->head());EXPECT_EQ(store->head()->revision,payload.revision);}
        else{EXPECT_EQ(store->head(),expected);}
        const auto resumed=store->publish(expected,payload,window());EXPECT_EQ(resumed.changed,!selected);
        EXPECT_EQ(identities(store->inventory(window())),original);EXPECT_EQ(store->selected(window())->frontier().revision,already_committed?2U:1U);
    }
}
INSTANTIATE_TEST_SUITE_P(CommitBoundaries,RaucHealthCheckpointStoreCut,::testing::Values(health_store::CommitStep::bank_synced,
    health_store::CommitStep::head_staged,health_store::CommitStep::head_exchanged,health_store::CommitStep::directory_synced));
TEST_F(RaucHealthCheckpointStore, PartialInactiveWriteAndLostDirectoryAckReopenWithTheAuthoritativeHead){
    auto store=create();(void)store->publish({},initial(),window());const auto expected=store->head();const auto payload=successor(*store);
    const auto original=identities(store->inventory(window()));
    io->partial_write=true;EXPECT_THROW(store->publish(expected,payload,window()),std::exception);
    EXPECT_THROW(store->selected(window()),std::exception);store.reset();io->partial_write=false;
    store=reopen();EXPECT_EQ(store->head(),expected);
    io->fail_directory_sync=true;EXPECT_THROW(store->publish(expected,payload,window()),std::exception);
    store.reset();store=reopen();ASSERT_TRUE(store->head());EXPECT_EQ(store->head()->revision,2U);
    EXPECT_FALSE(store->publish(expected,payload,window()).changed);EXPECT_EQ(identities(store->inventory(window())),original);
}
TEST_F(RaucHealthCheckpointStore, SameBytesOnAReplacementInodeCannotReopenAndAHoleCannotBeRepaired){
    auto store=create();(void)store->publish({},initial(),window());store.reset();
    file_test::TempRoot saved;
    for(const auto name:{health_store::banks[1],health_store::binding}){
        const auto path=root.path/std::string(name);const auto bytes=file_test::get(path);
        std::filesystem::rename(path,saved.path/"original");file_test::put(path,bytes);
        EXPECT_THROW(reopen(),std::exception);
        ASSERT_TRUE(std::filesystem::remove(path));std::filesystem::rename(saved.path/"original",path);
    }
    store=reopen();const auto allocations=io->allocations;
    const auto path=root.path/std::string(health_store::banks[1]);
    const int fd=::open(path.c_str(),O_RDWR|O_CLOEXEC);ASSERT_GE(fd,0);
    ASSERT_EQ(::fallocate(fd,FALLOC_FL_PUNCH_HOLE|FALLOC_FL_KEEP_SIZE,0,4096),0);ASSERT_EQ(::close(fd),0);
    EXPECT_THROW(store->selected(window()),std::exception);store.reset();
    EXPECT_THROW(reopen(),std::exception);
    EXPECT_EQ(io->allocations,allocations);
}
TEST_F(RaucHealthCheckpointStore, StaleHeadWrongScopeAndCorruptActivePaddingCannotBeAccepted){
    auto store=create();(void)store->publish({},initial(),window());const auto previous=store->head();const auto payload=successor(*store);
    (void)store->publish(previous,payload,window());
    EXPECT_THROW(store->publish(previous,initial(),window()),std::exception);
    EXPECT_THROW(reopen(),std::exception);
    auto wrong=installed.installed;wrong.job=std::string(32,'f');store.reset();
    EXPECT_THROW(health_store::Store(root.path,wrong,window()),std::exception);
    const auto path=root.path/std::string(health_store::banks[1]);const auto original=file_test::get(path);
    auto bytes=original;bytes.back()=1;file_test::put(path,bytes);
    EXPECT_THROW(reopen(),std::exception);
    file_test::put(path,original);file_test::put(root.path/std::string(health_store::active),std::string(health_store::small_bytes,'\0'));
    EXPECT_THROW(reopen(),std::exception);
}

TEST(RaucHealthCheckpointReader, ThirtyTwoCompletedBootFrontiersKeepTheSameBoundedWitnessSet){
    const ActivationFixture installed;
    std::string sector,previous_good,previous_checkpoint;
    std::optional<health_checkpoint::Verified> previous;
    for(unsigned char seed=33;seed<65;++seed){
        HealthFixture health(installed,installed.installed.target,seed,5);
        if(!sector.empty()){
            auto state=slots::variables(sector);state.at("BOOT_B_LEFT")="2";rebase_health(health,state);
        }
        const auto revision=static_cast<std::uint32_t>(seed-32U);SCOPED_TRACE(revision);
        const auto payload=health_checkpoint_payload(installed,health,revision,previous_good,revision,previous_checkpoint);
        auto current=read_health_checkpoint(payload,installed.installed);
        EXPECT_EQ(current.payload().witnesses.size(),11U);
        EXPECT_EQ(current.frontier().revision,revision);
        EXPECT_EQ(current.frontier().boot,health.boot);
        EXPECT_LT(health_checkpoint::encode(payload).size(),health_checkpoint::maximum_bytes);
        if(previous){EXPECT_NO_THROW(health_checkpoint::verify_successor(*previous,current));}
        previous_good=current.payload().last_good_sha256;previous_checkpoint=current.sha256();
        sector=health.sector;previous=std::move(current);
    }
}
TEST(RaucHealthCheckpointReader, RejectsUnpinnedUnknownIncompleteAndMixedProofs){
    const ActivationFixture installed;
    const HealthFixture health(installed,installed.installed.target,2,5);
    const auto payload=health_checkpoint_payload(installed,health);
    const auto raw=health_checkpoint::encode(payload);
    ASSERT_NO_THROW(read_health_checkpoint(payload,installed.installed));
    EXPECT_THROW(health_checkpoint::verify(raw,{1,digest('f')},installed.installed),std::exception);
    EXPECT_THROW(health_checkpoint::verify(raw,{2,install::record::sha(raw)},installed.installed),std::exception);
    const auto reject=[&](const std::string& bytes){
        EXPECT_THROW(health_checkpoint::verify(bytes,{1,install::record::sha(bytes)},installed.installed),std::exception);
    };
    for(unsigned probe=0;probe<13;++probe){
        SCOPED_TRACE(probe);auto wire=install::Json::parse(raw);
        const auto receipt="healthy-"+health.operation+"-receipt.json";
        switch(probe){
        case 0:wire["version"]=2;break;
        case 1:wire["generation"]=2;break;
        case 2:wire["health_revision"]=2;break;
        case 3:wire["previous_sha256"]=digest('f');break;
        case 4:wire["install_sha256"]=digest('f');break;
        case 5:wire["last_good_sha256"]=digest('f');break;
        case 6:wire["unknown"]=false;break;
        case 7:wire["witnesses"].erase(receipt);break;
        case 8:wire["witnesses"].erase("health-plan-"+health.operation+".json");break;
        case 9:wire["witnesses"]["unrelated.json"]="{}";break;
        case 10:wire["witnesses"][receipt]=std::string(health_checkpoint::maximum_witness_bytes+1,'x');break;
        case 11:{
            const auto name="health-admission-02000000000000000000000000000000.json";
            auto admission=install::Json::parse(wire["witnesses"][name].get<std::string>());
            admission["native_sha256"]=digest('f');wire["witnesses"][name]=admission.dump();break;
        }
        default:wire["witnesses"]["disarm-1-receipt.json"]="{}";break;
        }
        reject(wire.dump()+'\n');
    }
    reject(raw+' ');
    reject("{\"version\":1,"+raw.substr(1));
    reject(std::string(health_checkpoint::maximum_bytes+1,'x'));
    auto nested=install::Json::parse(raw);nested["witnesses"]["nested"]={{{{"too_deep",1}}}};reject(nested.dump()+'\n');
    auto other=installed.installed;other.job=std::string(32,'f');
    EXPECT_THROW(health_checkpoint::verify(raw,{1,install::record::sha(raw)},other),std::exception);
}
TEST(RaucHealthCheckpointReader, SuccessorRejectsRewindSkippedBootAndUnrelatedHead){
    const ActivationFixture installed;
    const HealthFixture first(installed,installed.installed.target,2,5),second(installed,installed.installed.target,3,5);
    const auto a=read_health_checkpoint(health_checkpoint_payload(installed,first),installed.installed);
    auto payload=health_checkpoint_payload(installed,second,2,a.payload().last_good_sha256,2,a.sha256());
    const auto b=read_health_checkpoint(payload,installed.installed);
    EXPECT_NO_THROW(health_checkpoint::verify_successor(a,b));
    EXPECT_THROW(health_checkpoint::verify_successor(b,a),std::exception);
    payload.previous_sha256=digest('f');
    EXPECT_THROW(health_checkpoint::verify_successor(a,read_health_checkpoint(payload,installed.installed)),std::exception);
    payload=health_checkpoint_payload(installed,second,3,a.payload().last_good_sha256,2,a.sha256());
    EXPECT_THROW(health_checkpoint::verify_successor(a,read_health_checkpoint(payload,installed.installed)),std::exception);
    payload=health_checkpoint_payload(installed,second,2,a.payload().last_good_sha256,3,a.sha256());
    EXPECT_THROW(health_checkpoint::verify_successor(a,read_health_checkpoint(payload,installed.installed)),std::exception);
    payload=health_checkpoint_payload(installed,second,2,a.payload().last_good_sha256,UINT64_MAX,digest('f'));
    const auto saturated=read_health_checkpoint(payload,installed.installed);
    EXPECT_THROW(health_checkpoint::verify_successor(saturated,b),std::exception);
}
TEST(RaucHealthCheckpointReader, CrossSlotSuccessorRequiresTheExactFallbackEvidenceInBothDirections){
    for(const auto source:{Slot::a,Slot::b}){
        const FallbackFixture fixture(source);
        const auto a=read_health_checkpoint(health_checkpoint_payload(fixture.installed,fixture.confirmed),fixture.installed.installed);
        auto payload=health_checkpoint_payload(fixture.installed,fixture.recovered,2,a.payload().last_good_sha256,2,a.sha256());
        EXPECT_THROW(health_checkpoint::verify_successor(a,read_health_checkpoint(payload,fixture.installed.installed)),std::exception);
        const auto observation=nor::observe_fallback({a.last_good_bytes(),a.health_evidence()},fixture.before,
            fixture.recovered.boot,fixture.recovered.running);ASSERT_TRUE(observation);
        payload.witnesses.emplace(fallback::name(1,fixture.recovered.boot),fallback::encode(*observation));
        const auto b=read_health_checkpoint(payload,fixture.installed.installed);
        EXPECT_EQ(b.payload().witnesses.size(),12U);
        EXPECT_NO_THROW(health_checkpoint::verify_successor(a,b));
        auto changed=*observation;changed.previous_sha256=digest('f');
        payload.witnesses.at(fallback::name(1,fixture.recovered.boot))=fallback::encode(changed);
        EXPECT_THROW(read_health_checkpoint(payload,fixture.installed.installed),std::exception);
    }
}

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

class RaucHealthCheckpointSuffix:public RaucInstallJournal {
protected:
    ActivationFixture installation;
    HealthFixture base{installation,Slot::b,33,5};
    std::shared_ptr<const health_checkpoint::Verified> selected;
    void checkpoint(unsigned count=4){
        std::string sector,previous_good,previous_checkpoint;
        for(unsigned revision=1;revision<=count;++revision){
            HealthFixture health(installation,installation.installed.target,static_cast<unsigned char>(revision+32U),5);
            if(!sector.empty()){
                auto state=slots::variables(sector);state.at(slots::SlotRoles{health.running}.source().counter)="2";
                rebase_health(health,state);
            }
            const auto payload=health_checkpoint_payload(installation,health,revision,previous_good,revision,previous_checkpoint);
            auto next=std::make_shared<health_checkpoint::Verified>(read_health_checkpoint(payload,installation.installed));
            if(selected){health_checkpoint::verify_successor(*selected,*next);}
            selected=std::move(next);base=health;sector=health.sector;
            previous_good=selected->payload().last_good_sha256;previous_checkpoint=selected->sha256();
        }
    }
    std::shared_ptr<health_checkpoint::ReadOnlyView> reopen(){
        return std::make_shared<health_checkpoint::ReadOnlyView>(directory.get(),lease.get(),selected,::geteuid(),::getegid());
    }
    journal::Journal history(const std::shared_ptr<health_checkpoint::ReadOnlyView>& view){
        return {directory.get(),lease.get(),journal::DisarmPolicy::required,::geteuid(),::getegid(),{},journal::FallbackPolicy::supported,view};
    }
    plan_store::Journal plans(health_checkpoint::ReadOnlyView& view){
        return {directory.get(),lease.get(),::geteuid(),::getegid(),{},journal::FallbackPolicy::supported,&view};
    }
    inventory::Snapshot inspect(health_checkpoint::ReadOnlyView& view){
        return inventory::capture(directory.get(),lease.get(),{},::geteuid(),::getegid(),inventory::FormatSet::fallback_install,&view);
    }
    HealthFixture next_health(){
        HealthFixture health(installation,base.running,66,5);
        auto state=slots::variables(base.sector);state.at(slots::SlotRoles{base.running}.source().counter)="2";
        rebase_health(health,state);return health;
    }
    health_checkpoint::Payload next_payload(const HealthFixture& health){
        return health_checkpoint_payload(installation,health,selected->frontier().revision+1U,selected->payload().last_good_sha256,
            selected->payload().revision+1U,selected->sha256());
    }
    std::pair<std::string,std::string> role(const health_checkpoint::Payload& payload,sbk::edge::rauc_fixed_health_slots::Role kind){
        for(const auto& row:payload.witnesses){if(sbk::edge::rauc_fixed_health_slots::role(row.first)==kind){return row;}}
        throw std::logic_error("suffix fixture role missing");
    }
    void put_role(const health_checkpoint::Payload& payload,sbk::edge::rauc_fixed_health_slots::Role kind){
        const auto [name,bytes]=role(payload,kind);put(name,bytes);
    }
};
TEST_F(RaucHealthCheckpointSuffix, ReopensTheFourthFrontierWithoutItsPrefixAndCannotWrite){
    checkpoint();
    for(unsigned reopen_count=0;reopen_count<2;++reopen_count){
        auto view=reopen();const auto state=history(view).snapshot();
        ASSERT_TRUE(state.latest_good);EXPECT_EQ(state.latest_good->value.revision,4U);
        EXPECT_EQ(state.latest_good->bytes,selected->last_good_bytes());
        EXPECT_EQ(plans(*view).load(base.operation),selected->plan());
        const auto inventory=inspect(*view);ASSERT_TRUE(inventory.install);EXPECT_FALSE(inventory.install->pending);
        EXPECT_EQ(inventory.health_checkpoint_sha256,selected->sha256());
        const auto boot=generation_source::capture_sector(directory.get(),lease.get(),base.boot,base.running,base.sector,
            ::geteuid(),::getegid(),view);
        EXPECT_EQ(boot.installed,installation.installed);EXPECT_FALSE(boot.recovery_only);
        EXPECT_THROW(view->check_completion_capacity(),std::runtime_error);
        EXPECT_THROW(view->publish("unrelated.json","{}",{},{}),std::runtime_error);
    }
    EXPECT_EQ(std::distance(std::filesystem::directory_iterator(root),std::filesystem::directory_iterator{}),1);
}
TEST_F(RaucHealthCheckpointSuffix, FifthBootRemainsPendingUntilItsExactLastGoodAppears){
    namespace fixed=sbk::edge::rauc_fixed_health_slots;
    checkpoint();const auto health=next_health();const auto payload=next_payload(health);
    unsigned stage{};
    for(const auto kind:{fixed::Role::admission,fixed::Role::intent,fixed::Role::plan,fixed::Role::receipt,fixed::Role::good}){
        put_role(payload,kind);auto view=reopen();const auto state=history(view).snapshot();
        ASSERT_TRUE(state.latest_good);EXPECT_EQ(state.latest_good->value.revision,stage==4?5U:4U);
        const auto inventory=inspect(*view);ASSERT_TRUE(inventory.install);EXPECT_EQ(inventory.install->pending,stage!=4);
        if(stage>=2){ASSERT_TRUE(plans(*view).load(health.operation));EXPECT_EQ(plans(*view).load(health.operation)->expected.revision,5U);}
        ++stage;
    }
}
TEST_F(RaucHealthCheckpointSuffix, NoEffectClosesTheAttemptWithoutReplacingThePreviousGood){
    namespace fixed=sbk::edge::rauc_fixed_health_slots;
    checkpoint();const auto health=next_health();const auto payload=next_payload(health);
    for(const auto kind:{fixed::Role::admission,fixed::Role::intent,fixed::Role::plan}){put_role(payload,kind);}
    const auto plan=health_plan::decode(role(payload,fixed::Role::plan).second);ASSERT_TRUE(plan);
    const auto actual=planned_observation(health,health.before_sector,health.boot);
    const auto outcome=health_plan::no_effect(health.health_intent,plan,actual,true);
    put("healthy-"+health.operation+"-outcome.json",outcome.dump()+'\n');
    auto view=reopen();const auto state=history(view).snapshot();
    ASSERT_TRUE(state.latest_good);EXPECT_EQ(state.latest_good->bytes,selected->last_good_bytes());
    EXPECT_FALSE(inspect(*view).install->pending);
    EXPECT_EQ(plans(*view).recover(health.operation,actual,true).at("phase"),"unchanged_observed");
    EXPECT_FALSE(std::filesystem::exists(root/health_checkpoint::good_name(1,5)));
}
TEST_F(RaucHealthCheckpointSuffix, PartialIntentAndReceiptStayPendingAndRecoveryCannotWriteThroughTheView){
    namespace fixed=sbk::edge::rauc_fixed_health_slots;
    checkpoint();const auto health=next_health();const auto payload=next_payload(health);
    put_role(payload,fixed::Role::admission);
    const auto intent=role(payload,fixed::Role::intent),receipt=role(payload,fixed::Role::receipt);
    const auto intent_stage="healthy-"+health.operation+"-intent.next";
    put(intent_stage,intent.second.substr(0,32));
    {auto view=reopen();EXPECT_TRUE(inspect(*view).health_staging);EXPECT_TRUE(inspect(*view).install->pending);
     EXPECT_EQ(history(view).snapshot().latest_good->value.revision,4U);}
    ASSERT_TRUE(std::filesystem::remove(root/intent_stage));
    put_role(payload,fixed::Role::intent);put_role(payload,fixed::Role::plan);
    const auto receipt_stage="healthy-"+health.operation+"-receipt.next";
    put(receipt_stage,receipt.second.substr(0,32));
    auto view=reopen();EXPECT_TRUE(inspect(*view).health_staging);EXPECT_TRUE(inspect(*view).install->pending);
    EXPECT_THROW(plans(*view).recover(health.operation,planned_observation(health,health.sector,health.boot),true),std::runtime_error);
    EXPECT_EQ(std::filesystem::file_size(root/receipt_stage),32U);
    EXPECT_FALSE(std::filesystem::exists(root/receipt.first));
    EXPECT_EQ(history(view).snapshot().latest_good->value.revision,4U);
}
TEST_F(RaucHealthCheckpointSuffix, PendingStatusCannotHideAMixedAdmissionOrAnInvalidPredecessor){
    namespace fixed=sbk::edge::rauc_fixed_health_slots;
    checkpoint();const auto health=next_health();const auto payload=next_payload(health);
    put_role(payload,fixed::Role::admission);put_role(payload,fixed::Role::intent);
    const auto admission=role(payload,fixed::Role::admission);
    auto changed=install::Json::parse(admission.second);changed["native_sha256"]=digest('f');put(admission.first,changed.dump());
    EXPECT_THROW(reopen()->logical_records(),std::exception);
    put(admission.first,admission.second);
    auto plan=health_plan::decode(role(payload,fixed::Role::plan).second);ASSERT_TRUE(plan);
    plan->expected.previous_sha256=digest('f');put(role(payload,fixed::Role::plan).first,health_plan::encode(*plan));
    EXPECT_THROW(reopen()->logical_records(),std::exception);
    put_role(payload,fixed::Role::plan);put_role(payload,fixed::Role::good);
    EXPECT_THROW(reopen()->logical_records(),std::exception);
    put_role(payload,fixed::Role::receipt);
    EXPECT_NO_THROW(reopen()->logical_records());
    put(health_checkpoint::good_name(1,4),selected->last_good_bytes());
    EXPECT_THROW(reopen()->logical_records(),std::exception);
}
TEST_F(RaucHealthCheckpointSuffix, RejectsAChangedOwnerLockWithoutCreatingAReplacement){
    checkpoint();auto view=reopen();ASSERT_NO_THROW(view->logical_records());
    std::filesystem::rename(root/"owner.lock",root/"owner.saved");put("owner.lock","");
    EXPECT_THROW(view->logical_records(),std::exception);
    ASSERT_TRUE(std::filesystem::remove(root/"owner.lock"));std::filesystem::rename(root/"owner.saved",root/"owner.lock");
    view.reset();EXPECT_NO_THROW(reopen()->logical_records());
}
class RaucHealthCheckpointFallbackSuffix:public RaucHealthCheckpointSuffix,public ::testing::WithParamInterface<Slot>{};
TEST_P(RaucHealthCheckpointFallbackSuffix, PendingFallbackAndItsCompletedFrontierPreserveTheSameBootBinding){
    namespace fixed=sbk::edge::rauc_fixed_health_slots;
    const FallbackFixture fixture(GetParam());installation=fixture.installed;base=fixture.confirmed;
    selected=std::make_shared<health_checkpoint::Verified>(read_health_checkpoint(
        health_checkpoint_payload(installation,base),installation.installed));
    const auto observation=nor::observe_fallback({selected->last_good_bytes(),selected->health_evidence()},fixture.before,
        fixture.recovered.boot,fixture.recovered.running);ASSERT_TRUE(observation);
    const auto observation_name=fallback::name(1,fixture.recovered.boot);put(observation_name,fallback::encode(*observation));
    {
        auto view=reopen();const auto state=history(view).snapshot();EXPECT_TRUE(state.fallback_pending);
        EXPECT_TRUE(inspect(*view).install->pending);EXPECT_EQ(state.latest_good->value.running,base.running);
    }
    auto payload=next_payload(fixture.recovered);payload.witnesses.emplace(observation_name,fallback::encode(*observation));
    for(const auto kind:{fixed::Role::admission,fixed::Role::intent,fixed::Role::plan,fixed::Role::receipt,fixed::Role::good}){put_role(payload,kind);}
    install::Json binding;
    {
        auto view=reopen();const auto state=history(view).snapshot();EXPECT_FALSE(state.fallback_pending);
        EXPECT_EQ(state.latest_good->value.running,GetParam());EXPECT_FALSE(inspect(*view).install->pending);
        const auto boot=generation_source::capture_sector(directory.get(),lease.get(),fixture.recovered.boot,GetParam(),fixture.recovered.sector,
            ::geteuid(),::getegid(),view);EXPECT_TRUE(boot.proves_source_fallback(GetParam()));binding=boot.binding();
    }
    auto next=std::make_shared<health_checkpoint::Verified>(read_health_checkpoint(payload,installation.installed));
    EXPECT_NO_THROW(health_checkpoint::verify_successor(*selected,*next));selected=std::move(next);
    for(const auto& [name,bytes]:payload.witnesses){(void)bytes;if(std::filesystem::exists(root/name)){ASSERT_TRUE(std::filesystem::remove(root/name));}}
    auto view=reopen();EXPECT_EQ(plans(*view).load(fixture.recovered.operation),selected->plan());
    const auto boot=generation_source::capture_sector(directory.get(),lease.get(),fixture.recovered.boot,GetParam(),fixture.recovered.sector,
        ::geteuid(),::getegid(),view);EXPECT_EQ(boot.binding(),binding);
    EXPECT_EQ(std::distance(std::filesystem::directory_iterator(root),std::filesystem::directory_iterator{}),1);
}
INSTANTIATE_TEST_SUITE_P(BothDirections,RaucHealthCheckpointFallbackSuffix,::testing::Values(Slot::a,Slot::b));

namespace health_window=sbk::edge::rauc_health_window;
class RaucRollingHealthPublisher:public RaucInstallJournal {
protected:
    file_test::TempRoot storage_root;
    ActivationFixture installed;
    std::shared_ptr<health_window::Publisher> publisher;
    std::shared_ptr<HealthStoreIo> io=std::make_shared<HealthStoreIo>();
    sbk::edge::boot_effect_lab::Clock clock;
    // Creating the store fsyncs six preallocated files; the shared 500 ms lab window is too tight on slow CI disks.
    // Only the fixture deadline is widened. The store's own liveness checks are unchanged.
    auto operation(){
        const auto now=clock.now();if(!now){throw std::runtime_error("clock");}
        return sbk::edge::update::UpdateWindow{clock,*now,now->monotonic_ms+30000,5,{}};
    }
    void initialize(){
        file_test::files(storage_root.path).reset();
        auto store=health_window::Store::create(storage_root.path,installed.installed,operation(),io);
        const HealthFixture sample(installed,installed.installed.target,33,5);
        const auto evidence=health_checkpoint_payload(installed,sample);
        (void)store->publish({},health_window::Publisher::initial(evidence.witnesses,installed.installed),operation());
        publisher=std::make_shared<health_window::Publisher>(health_window::Publisher::StorageOnlyLab::explicit_fixture,
            directory.get(),lease.get(),std::move(store),installed.installed,::geteuid(),::getegid());
    }
    void reopen(){
        publisher.reset();auto store=std::make_unique<health_window::Store>(storage_root.path,installed.installed,operation(),io);
        publisher=std::make_shared<health_window::Publisher>(health_window::Publisher::StorageOnlyLab::explicit_fixture,
            directory.get(),lease.get(),std::move(store),installed.installed,::geteuid(),::getegid());
    }
    journal::Journal history(){return {directory.get(),lease.get(),journal::DisarmPolicy::required,::geteuid(),::getegid(),{},journal::FallbackPolicy::supported,publisher};}
    plan_store::Journal plans(){return {directory.get(),lease.get(),::geteuid(),::getegid(),{},journal::FallbackPolicy::supported,publisher.get()};}
    bool admit(const HealthFixture& health){
        auto boot=health.boot;std::erase(boot,'-');const auto context=install::Json::parse(health.health_intent).at("context");
        const auto body=install::Json{{"format","sbk.edge.native-health-admission"},{"version",1},
            {"native_sha256",context.at("native_admission_sha256")},{"admission",context.at("admission")}}.dump();
        return publisher->publish("health-admission-"+boot+".json",body,{},{});
    }
    journal::LastGoodEntry confirm(const HealthFixture& health){
        const auto intent=install::Json::parse(health.health_intent);
        (void)plans().publish_intent(intent);
        (void)plans().prepare_native(intent,nor::health_preimage_stamp(health.before_sector,{health.running}),health.nor,health.running);
        (void)plans().publish_receipt(install::Json::parse(health_plan::expected_receipt(health.health_intent)));
        return history().record_good(installed.installed.generation,health.boot,health.running,health.operation,health.nor);
    }
    auto inspect(){return inventory::capture(directory.get(),lease.get(),{},::geteuid(),::getegid(),inventory::FormatSet::fallback_install,publisher.get());}
    auto physical_inodes(){
        std::set<std::pair<std::uint64_t,std::uint64_t>> rows;
        for(const auto& entry:std::filesystem::directory_iterator(storage_root.path)){
            struct stat info{};if(::stat(entry.path().c_str(),&info)){throw std::runtime_error("window fixture inode");}
            rows.emplace(static_cast<std::uint64_t>(info.st_dev),static_cast<std::uint64_t>(info.st_ino));
        }return rows;
    }
};
TEST_F(RaucRollingHealthPublisher, TwelveActualJournalHealthCyclesReopenAndCompactWithoutMoreFilesOrAllocation){
    initialize();const auto original=physical_inodes();const auto allocations=io->allocations,creates=io->creates,truncates=io->truncates;
    io->deny_allocation=true;std::string sector,previous_good;
    for(unsigned seed=33;seed<45;++seed){
        SCOPED_TRACE(seed);HealthFixture health(installed,Slot::b,static_cast<unsigned char>(seed),5);
        if(!sector.empty()){auto state=slots::variables(sector);state.at("BOOT_B_LEFT")="2";rebase_health(health,state);}
        ASSERT_TRUE(admit(health));reopen();EXPECT_TRUE(inspect().install->pending);
        const auto good=confirm(health);EXPECT_EQ(good.value.revision,seed-32U);EXPECT_EQ(good.value.previous_sha256,previous_good);
        EXPECT_FALSE(inspect().install->pending);EXPECT_TRUE(publisher->compact(operation()).changed);reopen();
        EXPECT_EQ(history().latest_good()->bytes,good.bytes);EXPECT_EQ(plans().load(health.operation)->expected,good.value);
        EXPECT_FALSE(inspect().install->pending);EXPECT_EQ(publisher->logical_records().size(),11U);
        const auto source=generation_source::capture_sector(directory.get(),lease.get(),health.boot,health.running,health.sector,
            ::geteuid(),::getegid(),publisher);EXPECT_EQ(source.installed,installed.installed);EXPECT_FALSE(source.recovery_only);
        EXPECT_FALSE(admit(health));EXPECT_EQ(physical_inodes(),original);
        previous_good=install::record::sha(good.bytes);sector=health.sector;
    }
    EXPECT_EQ(io->allocations,allocations);EXPECT_EQ(io->creates,creates);EXPECT_EQ(io->truncates,truncates);
    EXPECT_EQ(std::distance(std::filesystem::directory_iterator(root),std::filesystem::directory_iterator{}),1);
}
TEST_F(RaucRollingHealthPublisher, OriginalWriteWindowFencesPendingAndCompletedOperationsAcrossReopen){
    initialize();
    const HealthFixture first(installed,Slot::b,33,5);
    ASSERT_TRUE(admit(first));
    struct ControlledClock final:sbk::edge::update::UpdateClock {
        sbk::edge::update::ClockPair sample{1000,1000};
        std::optional<sbk::edge::update::ClockPair> now() const noexcept override {return sample;}
    } request_clock;
    const sbk::edge::update::UpdateWindow request_window{request_clock,request_clock.sample,2000,5,{}};
    auto request=publisher->scope_write(request_window);
    EXPECT_THROW(publisher->scope_write(operation()),std::exception);
    auto intent=install::Json::parse(first.health_intent);
    ASSERT_EQ(plans().publish_intent(intent),journal::Begin::published);
    (void)plans().prepare_native(intent,nor::health_preimage_stamp(first.before_sector,{first.running}),first.nor,first.running);
    request_clock.sample={2001,2001};
    EXPECT_THROW(plans().publish_receipt(install::Json::parse(health_plan::expected_receipt(first.health_intent))),std::exception);
    request.reset();reopen();
    EXPECT_EQ(plans().intent_bytes(first.operation),first.health_intent);
    EXPECT_TRUE(plans().load(first.operation));
    const sbk::edge::update::UpdateWindow recovery_window{request_clock,request_clock.sample,3000,5,{}};
    {
        auto recovery=publisher->scope_write(recovery_window);
        EXPECT_FALSE(publisher->compact_completed(recovery_window));
        const auto restored=plans().recover(first.operation,planned_observation(first,first.sector,first.boot),true);
        EXPECT_EQ(restored.at("phase"),"confirmed");
    }
    std::stop_source stopped;
    auto original=recovery_window;
    original.stop=stopped.get_token();
    {
        auto maintenance=publisher->scope_write(original);
        EXPECT_THROW(publisher->compact(recovery_window,[&](health_store::CommitStep phase){
            if(phase==health_store::CommitStep::bank_synced){stopped.request_stop();}
        }),std::exception);
    }
    reopen();
    EXPECT_TRUE(history().latest_good());
    EXPECT_FALSE(publisher->committed_health_checkpoint()->boundary.state().latest_good);
    auto maintenance=publisher->scope_write(recovery_window);
    EXPECT_TRUE(publisher->compact_completed(recovery_window));
    EXPECT_FALSE(publisher->compact_completed(recovery_window));
}
class RaucRollingHealthPublisherNoEffect:public RaucRollingHealthPublisher,public ::testing::WithParamInterface<bool>{};
TEST_P(RaucRollingHealthPublisherNoEffect, NoEffectCannotReplayAndOnlyANewCompletedBootCanRetireItsClosedRecords){
    initialize();const HealthFixture first(installed,Slot::b,33,5);ASSERT_TRUE(admit(first));const auto good=confirm(first);
    if(GetParam()){(void)publisher->compact(operation());}
    HealthFixture failed(installed,Slot::b,34,5);auto state=slots::variables(first.sector);state.at("BOOT_B_LEFT")="2";rebase_health(failed,state);
    ASSERT_TRUE(admit(failed));const auto intent=install::Json::parse(failed.health_intent);
    (void)plans().publish_intent(intent);(void)plans().prepare_native(intent,nor::health_preimage_stamp(failed.before_sector,{failed.running}),failed.nor,failed.running);
    EXPECT_EQ(plans().recover(failed.operation,planned_observation(failed,failed.before_sector,failed.boot),true).at("phase"),"unchanged_observed");
    reopen();EXPECT_FALSE(inspect().install->pending);EXPECT_EQ(history().latest_good()->bytes,good.bytes);
    EXPECT_THROW(plans().publish_intent(intent),std::exception);
    EXPECT_THROW(publisher->compact(operation()),std::exception);
    HealthFixture next(installed,Slot::b,35,5);state.at("BOOT_B_LEFT")="1";rebase_health(next,state);
    ASSERT_TRUE(admit(next));const auto second=confirm(next);EXPECT_EQ(second.value.revision,2U);
    (void)publisher->compact(operation());reopen();EXPECT_EQ(history().latest_good()->bytes,second.bytes);
    EXPECT_FALSE(plans().outcome(failed.operation));EXPECT_FALSE(inspect().install->pending);
}
INSTANTIATE_TEST_SUITE_P(WithOrWithoutPriorCut,RaucRollingHealthPublisherNoEffect,::testing::Values(false,true));
TEST_F(RaucRollingHealthPublisher, PendingAdmissionBlocksCompactionAndWrongPublicationCannotMutateTheWindow){
    initialize();const HealthFixture first(installed,Slot::b,33,5);ASSERT_TRUE(admit(first));(void)confirm(first);
    const HealthFixture next(installed,Slot::b,34,5);ASSERT_TRUE(admit(next));const auto before=publisher->logical_records();
    EXPECT_TRUE(inspect().install->pending);EXPECT_THROW(publisher->compact(operation()),std::exception);
    EXPECT_THROW(publisher->publish("unknown.json","{}",{},{}),std::exception);
    auto changed=before.at("health-admission-22000000000000000000000000000000.json");changed+=' ';
    EXPECT_THROW(publisher->publish("health-admission-22000000000000000000000000000000.json",changed,{},{}),std::exception);
    EXPECT_EQ(publisher->logical_records(),before);reopen();EXPECT_EQ(publisher->logical_records(),before);
}
class RaucRollingHealthPublisherCut:public RaucRollingHealthPublisher,public ::testing::WithParamInterface<health_store::CommitStep>{};
TEST_P(RaucRollingHealthPublisherCut, CompactionProcessExitPreservesJournalResultAndCanRetryTheSameCut){
    initialize();const HealthFixture health(installed,Slot::b,33,5);ASSERT_TRUE(admit(health));const auto good=confirm(health);
    const auto before=physical_inodes();publisher.reset();
    const auto child=::fork();ASSERT_GE(child,0);
    if(child==0){try{reopen();(void)publisher->compact(operation(),[phase=GetParam()](health_store::CommitStep step){if(step==phase){::_exit(86);}});}
        catch(...){::_exit(87);}::_exit(88);}
    int status{};pid_t waited{};do{waited=::waitpid(child,&status,0);}while(waited<0&&errno==EINTR);
    ASSERT_EQ(waited,child);ASSERT_TRUE(WIFEXITED(status));ASSERT_EQ(WEXITSTATUS(status),86);reopen();
    EXPECT_EQ(history().latest_good()->bytes,good.bytes);EXPECT_FALSE(inspect().install->pending);
    const bool committed=GetParam()==health_store::CommitStep::head_exchanged||GetParam()==health_store::CommitStep::directory_synced;
    EXPECT_EQ(publisher->compact(operation()).changed,!committed);reopen();
    EXPECT_EQ(publisher->logical_records().size(),11U);EXPECT_EQ(physical_inodes(),before);
}
INSTANTIATE_TEST_SUITE_P(CommitBoundaries,RaucRollingHealthPublisherCut,::testing::Values(health_store::CommitStep::bank_synced,
    health_store::CommitStep::head_staged,health_store::CommitStep::head_exchanged,health_store::CommitStep::directory_synced));
class RaucRollingHealthPublisherFallback:public RaucRollingHealthPublisher,public ::testing::WithParamInterface<Slot>{};
TEST_P(RaucRollingHealthPublisherFallback, BothFallbackDirectionsKeepTheBootBindingAcrossDurableCompaction){
    const FallbackFixture fixture(GetParam());installed=fixture.installed;initialize();
    ASSERT_TRUE(admit(fixture.confirmed));const auto previous=confirm(fixture.confirmed);(void)publisher->compact(operation());reopen();
    const auto observation=nor::observe_fallback({previous.bytes,{fixture.confirmed.install_intent,fixture.confirmed.install_receipt,
        fixture.confirmed.activation_intent,fixture.confirmed.health_intent,health_plan::expected_receipt(fixture.confirmed.health_intent)}},
        fixture.before,fixture.recovered.boot,fixture.recovered.running);ASSERT_TRUE(observation);
    const fallback_store::Journal observations(directory.get(),lease.get(),::geteuid(),::getegid(),{},publisher.get());
    EXPECT_EQ(observations.publish(*observation),journal::Begin::published);reopen();EXPECT_TRUE(inspect().install->pending);
    ASSERT_TRUE(admit(fixture.recovered));const auto completed=confirm(fixture.recovered);EXPECT_EQ(completed.value.running,GetParam());
    const auto before=generation_source::capture_sector(directory.get(),lease.get(),fixture.recovered.boot,GetParam(),fixture.recovered.sector,
        ::geteuid(),::getegid(),publisher).binding();
    (void)publisher->compact(operation());reopen();EXPECT_EQ(history().latest_good()->bytes,completed.bytes);
    const auto after=generation_source::capture_sector(directory.get(),lease.get(),fixture.recovered.boot,GetParam(),fixture.recovered.sector,
        ::geteuid(),::getegid(),publisher).binding();EXPECT_EQ(after,before);EXPECT_FALSE(inspect().install->pending);
}
INSTANTIATE_TEST_SUITE_P(BothDirections,RaucRollingHealthPublisherFallback,::testing::Values(Slot::a,Slot::b));

static_assert(!std::is_copy_constructible_v<sbk::edge::rauc_health_window_owner::Lease>);
static_assert(!std::is_move_constructible_v<sbk::edge::rauc_health_window_owner::Lease>);
class RaucHealthWindowRootOwner:public RaucRollingHealthPublisher {
public:
    ~RaucHealthWindowRootOwner() override {
        publisher.reset();scope.reset();peer_broker.reset();root_broker.reset();metadata_owner.reset();record_owner.reset();
    }
protected:
    void SetUp() override {
        // The production root-job broker only accepts a UID/GID 0 supervisor, so these fixtures need real root.
        if(::getuid()!=0||::getgid()!=0||::geteuid()!=0||::getegid()!=0){GTEST_SKIP()<<"requires an isolated UID/GID 0 broker test";}
        RaucRollingHealthPublisher::SetUp();
    }
    file_test::TempRoot context_root,selection_root,jobs_root,records_root,slot_a,slot_b;
    std::shared_ptr<sbk::edge::update::RootConfigPublisher> metadata_owner;
    std::unique_ptr<sbk::edge::update::RootJobRecordStore> record_owner;
    std::shared_ptr<const sbk::edge::update::RootConfigReservation> reservation;
    std::shared_ptr<sbk::edge::update::RootJobRecordSession> record_session;
    std::shared_ptr<const sbk::edge::update::RootJobBrokerLease> root_broker,peer_broker;
    std::shared_ptr<const sbk::edge::root_reader_source::HealthWindowFloor> floor;
    std::shared_ptr<const sbk::edge::rauc_health_window_owner::Lease> scope;
    std::shared_ptr<sbk::edge::boot_effect_lab::Clock> owner_clock=std::make_shared<sbk::edge::boot_effect_lab::Clock>();
    std::stop_source cancelled;
    std::array<journal::Fd,2> channel;
    journal::Fd a,b;
    sbk::edge::storage::ConfigBranchSelections initial_selection;
    void stage_reader(const std::filesystem::path& path){
        std::filesystem::create_directory(path/"bin");std::filesystem::create_directory(path/"etc");
        const auto helper=path/sbk::edge::root_reader_source::helper_path;
        std::filesystem::copy_file(SBK_EDGE_HEALTH_WINDOW_READER_PATH,helper);ASSERT_EQ(::chmod(helper.c_str(),0755),0);
        const journal::Fd fd(::open(helper.c_str(),O_RDONLY|O_CLOEXEC));ASSERT_GE(fd.get(),0);
        const auto stamp=sbk::edge::root_reader_source::stat(fd.get());
        const auto notes=sbk::edge::root_journal_readers::elf_notes_read(static_cast<std::uint64_t>(stamp.st_size),
            [&](std::uint64_t at,std::span<unsigned char> bytes){return sbk::edge::root_reader_source::read_at(fd.get(),at,bytes);});
        ASSERT_TRUE(notes&&notes->base);EXPECT_EQ(notes->health_window,sbk::edge::root_journal_readers::health_window_text);
        const auto metadata=install::Json{{"format","sbk.edge.qemu.root-reader-artifact"},{"version",1},
            {"helper",{{"path",sbk::edge::root_reader_source::helper_path},{"bytes",stamp.st_size},
                {"sha256",sbk::edge::root_reader_source::hash_file(fd.get(),static_cast<std::uint64_t>(stamp.st_size))}}},
            {"note_sha256",install::record::sha(*notes->base)},{"support",install::Json::parse(*notes->base)}};
        file_test::put(path/sbk::edge::root_reader_source::metadata_path,metadata.dump());
    }
    void attach_root(bool mapped_records=false,bool bind_existing=true){
        namespace update=sbk::edge::update;namespace storage=sbk::edge::storage;
        const auto reset=file_test::identifier(11);
        const storage::ConfigVersion current{file_test::identifier(12),"local",file_test::identifier(13),1,file_test::identifier(14)};
        const storage::ConfigVersion next{file_test::identifier(33),"local",file_test::identifier(34),1,file_test::identifier(35)};
        const storage::ConfigBranchSlotSelection old{"slot-a",digest('a'),0,{},{},file_test::identifier(10),reset,1,current,{}};
        const storage::ConfigBranchSlotSelection target{"slot-b",installed.installed.release_sha256,installed.installed.generation,
            installed.installed.job,installed.installed.job,file_test::identifier(32),reset,1,next,
            storage::ConfigBranchPreparedReference{file_test::identifier(36),digest('c')}};
        const storage::ConfigInstallContext context{file_test::identifier(1),1,{{old.slot,old.release_sha256,0,{},{}}}};
        initial_selection={file_test::identifier(2),file_test::identifier(3),1,{old}};
        for(const auto* path:{&context_root.path,&selection_root.path,&jobs_root.path}){file_test::files(*path).reset();}
        file_test::put(context_root.path/"install-context.json",*storage::encode_config_install_context(context));
        file_test::put(selection_root.path/"selection.json",*storage::encode_config_branch_selections(initial_selection));
        metadata_owner=std::make_shared<update::RootConfigPublisher>(file_test::files(context_root.path),file_test::files(selection_root.path),file_test::files(jobs_root.path));
        const update::RootConfigPublicationRequest request{"slot-a",1,1,target};
        const auto reserved=metadata_owner->reserve_job(file_test::identifier(70),request);ASSERT_TRUE(reserved.reservation);reservation=reserved.reservation;
        record_owner=std::make_unique<update::RootJobRecordStore>(file_test::files(records_root.path));
        update::RootJobRecordRequest resource{{file_test::identifier(71),installed.installed.job,installed.installed.job,"A","B",
            installed.installed.release_sha256,reset,installed.installed.generation,1},{{"journal",4096}}};
        if(mapped_records){resource=sbk::edge::rauc_journal_slots::Publisher::request(resource.scope,16);}
        auto record=record_owner->create(resource);ASSERT_TRUE(record.ok());record_session=record.session;
        ASSERT_EQ(metadata_owner->publish(request).phase,update::RootConfigPublicationPhase::complete);
        int ends[2]{};ASSERT_EQ(::socketpair(AF_UNIX,SOCK_SEQPACKET|SOCK_CLOEXEC,0,ends),0);
        channel[0]=journal::Fd(ends[0]);channel[1]=journal::Fd(ends[1]);const int enabled=1;
        for(const auto& fd:channel){ASSERT_EQ(::setsockopt(fd.get(),SOL_SOCKET,SO_PASSCRED,&enabled,sizeof(enabled)),0);}
        stage_reader(slot_a.path);stage_reader(slot_b.path);
        a=journal::Fd(::open(slot_a.path.c_str(),O_RDONLY|O_DIRECTORY|O_CLOEXEC));b=journal::Fd(::open(slot_b.path.c_str(),O_RDONLY|O_DIRECTORY|O_CLOEXEC));
        floor=std::make_shared<sbk::edge::root_reader_source::HealthWindowFloor>(a.get(),b.get(),::geteuid(),::getegid(),62);
        const update::RootJobBrokerPeer self{::getpid(),::geteuid(),::getegid()};const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
        auto issuer=std::async(std::launch::async,[&]{return update::issue_root_job_lease(channel[0].get(),self,*metadata_owner,reservation,record_session,deadline);});
        const auto peer=update::request_root_job_lease(channel[1].get(),self,target.prepared->plan_sha256,deadline);
        const auto root=issuer.get();ASSERT_EQ(root.error,update::RootJobBrokerError::none);ASSERT_EQ(peer.error,update::RootJobBrokerError::none);
        root_broker=root.lease;peer_broker=peer.lease;
        const auto sampled=owner_clock->now();ASSERT_TRUE(sampled);
        const update::UpdateWindow original{*owner_clock,*sampled,sampled->monotonic_ms+4000,5,cancelled.get_token()};
        scope=sbk::edge::rauc_health_window_owner::Lease::acquire(metadata_owner,reservation,record_session,root_broker,floor,owner_clock,original);
        ASSERT_TRUE(scope->permits(installed.installed));if(bind_existing){reopen_owned();}
    }
    void reopen_owned(){
        publisher.reset();auto store=std::make_unique<health_window::Store>(storage_root.path,installed.installed,scope->operation(),io);
        publisher=std::make_shared<health_window::Publisher>(scope,directory.get(),lease.get(),std::move(store),installed.installed,::geteuid(),::getegid());
    }
};
TEST_F(RaucHealthWindowRootOwner, RealBrokerResourcesAndBothReaderElfsPermitTheJournalAndReadonlyFrontend){
    initialize();attach_root();ASSERT_TRUE(scope);const HealthFixture health(installed,Slot::b,33,5);ASSERT_TRUE(admit(health));
    const auto good=confirm(health);(void)publisher->compact(operation());reopen_owned();
    EXPECT_EQ(history().latest_good()->bytes,good.bytes);EXPECT_FALSE(inspect().install->pending);EXPECT_NO_THROW(scope->check());
    publisher.reset();file_test::TempRoot input;const auto intent=input.path/"install.json";file_test::put(intent,install::encode_intent(installed.installed));
    const auto child=::fork();ASSERT_GE(child,0);
    if(child==0){
        const int output=::open((input.path/"inspection.json").c_str(),O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC,0600);
        if(output<0||::dup2(output,STDOUT_FILENO)<0){::_exit(87);}::close(output);
        ::execl(SBK_EDGE_HEALTH_WINDOW_READER_PATH,SBK_EDGE_HEALTH_WINDOW_READER_PATH,"--inspect-window",storage_root.path.c_str(),intent.c_str(),static_cast<char*>(nullptr));::_exit(88);
    }
    int status{};pid_t waited{};do{waited=::waitpid(child,&status,0);}while(waited<0&&errno==EINTR);
    ASSERT_EQ(waited,child);ASSERT_TRUE(WIFEXITED(status));ASSERT_EQ(WEXITSTATUS(status),0);
    const auto inspection=install::Json::parse(file_test::get(input.path/"inspection.json"));
    EXPECT_EQ(inspection.at("health_revision"),1);EXPECT_EQ(inspection.at("pending"),false);EXPECT_EQ(inspection.at("logical_records"),11);
    EXPECT_EQ(inspection.size(),6U);
}
class RaucHealthWindowRootRevocation:public RaucHealthWindowRootOwner,public ::testing::WithParamInterface<unsigned>{};
TEST_P(RaucHealthWindowRootRevocation, RevocationCannotWriteOrBeRenewedByAFreshCallerWindow){
    initialize();attach_root();ASSERT_TRUE(scope);const auto before=file_test::get(storage_root.path/std::string(health_store::active));
    const auto metadata_path=slot_b.path/sbk::edge::root_reader_source::metadata_path;
    const auto metadata=file_test::get(metadata_path);
    switch(GetParam()){
    case 0:record_owner->stop();break;
    case 1:peer_broker.reset();channel[1].reset();break;
    case 2:file_test::put(metadata_path,metadata+" ");break;
    case 3:{
        const auto observation=metadata_owner->inspect({},sbk::edge::update::RootMetadataRead::read_only);ASSERT_TRUE(observation.selection);
        auto selection=observation.selection->selections();++selection.revision;
        auto target=std::ranges::find(selection.slots,std::string("slot-b"),&sbk::edge::storage::ConfigBranchSlotSelection::slot);ASSERT_NE(target,selection.slots.end());
        ++target->reset_generation;target->reset_epoch=file_test::identifier(99);
        file_test::put(selection_root.path/"selection.json",*sbk::edge::storage::encode_config_branch_selections(selection));break;
    }
    case 4:cancelled.request_stop();break;
    default:owner_clock->offset+=30000;break;
    }
    const HealthFixture health(installed,Slot::b,33,5);
    EXPECT_THROW(admit(health),std::exception);
    EXPECT_THROW(publisher->logical_records(),std::exception);
    EXPECT_THROW(publisher->compact(operation()),std::exception);
    EXPECT_EQ(file_test::get(storage_root.path/std::string(health_store::active)),before);
    if(GetParam()==2){file_test::put(metadata_path,metadata);EXPECT_THROW(scope->check(),std::exception);}
}
INSTANTIATE_TEST_SUITE_P(OwnerInputs,RaucHealthWindowRootRevocation,::testing::Values(0U,1U,2U,3U,4U,5U));
TEST_F(RaucHealthWindowRootOwner, LostOwnerDuringCompactionCannotExchangeTheActiveHead){
    initialize();attach_root();ASSERT_TRUE(scope);const HealthFixture health(installed,Slot::b,33,5);ASSERT_TRUE(admit(health));const auto good=confirm(health);
    const auto before=file_test::get(storage_root.path/std::string(health_store::active));
    EXPECT_THROW(publisher->compact(operation(),[&](health_store::CommitStep phase){
        if(phase==health_store::CommitStep::bank_synced){record_owner->stop();}
    }),std::exception);
    EXPECT_EQ(file_test::get(storage_root.path/std::string(health_store::active)),before);publisher.reset();
    const health_window::Store diagnostic(storage_root.path,installed.installed,operation());
    const auto selected=diagnostic.selected(operation());ASSERT_TRUE(selected);
    EXPECT_EQ(selected->state().latest_good->bytes,good.bytes);EXPECT_FALSE(selected->anchor());
}

class RaucHealthWindowBootstrap:public RaucHealthWindowRootOwner {
protected:
    std::shared_ptr<sbk::edge::rauc_journal_slots::Publisher> activation_source;
    std::unique_ptr<health_window::Store> reserved;
    void reserve_and_activate(bool complete=true){
        file_test::files(storage_root.path).reset();
        reserved=health_window::Store::create(storage_root.path,installed.installed,operation(),io);
        attach_root(true,false);ASSERT_TRUE(scope);
        activation_source=std::make_shared<sbk::edge::rauc_journal_slots::Publisher>(record_session,directory.get(),lease.get(),
            installed.installed,true,::geteuid(),::getegid());
        const journal::Journal owner(directory.get(),lease.get(),journal::DisarmPolicy::required,::geteuid(),::getegid(),{},
            journal::FallbackPolicy::supported,activation_source);
        const auto disabled=disarm::bind(installed.installed,std::string(32,'c'),digest('e'),installed.installed.nor_before);
        ASSERT_EQ(owner.prepare_disarm(disabled,disabled.before),journal::DisarmBegin::already_disabled);
        (void)owner.complete_disarm(1,disabled.boot,disabled.source,disabled.after,true,false);
        (void)owner.prepare(installed.installed,observe(installed.installed,installed.installed.target_before_sha256));
        (void)owner.complete(1,observe(installed.installed,installed.installed.candidate_sha256),true,false);
        (void)owner.prepare_activation(installed.intent,installed.intent.before);
        if(complete){(void)owner.complete_activation(1,installed.intent.boot,installed.installed.source,installed.intent.after,true,false);}
    }
    void bind(const std::function<void(health_store::CommitStep)>& cut={}){
        publisher=health_window::Publisher::bootstrap_reserved(scope,directory.get(),lease.get(),std::move(reserved),
            installed.installed,*activation_source,::geteuid(),::getegid(),cut);
    }
};
TEST_F(RaucHealthWindowBootstrap, ReservedResourcesBindFromThisRootSessionAndReopenWithoutAllocation){
    reserve_and_activate();ASSERT_TRUE(scope&&reserved&&activation_source);
    const auto originals=physical_inodes();const auto source=activation_source->logical_records();
    const auto allocations=io->allocations,creates=io->creates,truncates=io->truncates;io->deny_allocation=true;
    bind();ASSERT_TRUE(publisher);EXPECT_EQ(publisher->logical_records(),source);
    const HealthFixture health(installed,Slot::b,33,5);ASSERT_TRUE(admit(health));const auto good=confirm(health);
    (void)publisher->compact(operation());reopen_owned();EXPECT_EQ(history().latest_good()->bytes,good.bytes);
    EXPECT_EQ(activation_source->logical_records(),source);EXPECT_EQ(physical_inodes(),originals);
    EXPECT_EQ(io->allocations,allocations);EXPECT_EQ(io->creates,creates);EXPECT_EQ(io->truncates,truncates);
}
TEST_F(RaucHealthWindowBootstrap, ActivationWithoutTerminalCannotBindTheHead){
    reserve_and_activate(false);ASSERT_TRUE(scope&&reserved&&activation_source);
    const auto before=file_test::get(storage_root.path/std::string(health_store::active));
    EXPECT_THROW(bind(),std::exception);EXPECT_EQ(file_test::get(storage_root.path/std::string(health_store::active)),before);
}
TEST_F(RaucHealthWindowBootstrap, ExistingCurrentAdmissionCannotBeDiscardedByBootstrap){
    reserve_and_activate();ASSERT_TRUE(scope&&reserved&&activation_source);
    const HealthFixture health(installed,Slot::b,33,5);const auto context=install::Json::parse(health.health_intent).at("context");
    const auto admission=install::Json{{"format","sbk.edge.native-health-admission"},{"version",1},
        {"native_sha256",context.at("native_admission_sha256")},{"admission",context.at("admission")}}.dump();
    ASSERT_TRUE(activation_source->publish("health-admission-21000000000000000000000000000000.json",admission,{},{}));
    const auto before=file_test::get(storage_root.path/std::string(health_store::active));
    EXPECT_THROW(bind(),std::exception);EXPECT_EQ(file_test::get(storage_root.path/std::string(health_store::active)),before);
}
TEST_F(RaucHealthWindowBootstrap, LostRootOwnerBetweenBankAndHeadCannotBootstrapFromStaging){
    reserve_and_activate();ASSERT_TRUE(scope&&reserved&&activation_source);
    const auto before=file_test::get(storage_root.path/std::string(health_store::active));
    EXPECT_THROW(bind([&](health_store::CommitStep step){if(step==health_store::CommitStep::bank_synced){record_owner->stop();}}),std::exception);
    EXPECT_EQ(file_test::get(storage_root.path/std::string(health_store::active)),before);
    const health_window::Store diagnostic(storage_root.path,installed.installed,operation());
    EXPECT_FALSE(diagnostic.head());EXPECT_FALSE(diagnostic.selected(operation()));
}
TEST_F(RaucHealthWindowBootstrap, ExpiredLeaseAfterBankSyncLeavesHeadUncommitted) {
    reserve_and_activate();
    ASSERT_TRUE(scope && reserved && activation_source);
    const auto before = file_test::get(storage_root.path / std::string(health_store::active));
    bool reached_bank_sync = false;
    EXPECT_THROW(bind([&](health_store::CommitStep step) {
        if (step == health_store::CommitStep::bank_synced) {
            reached_bank_sync = true;
            owner_clock->offset += 30000;
        }
    }), std::exception);
    EXPECT_TRUE(reached_bank_sync);
    EXPECT_EQ(file_test::get(storage_root.path / std::string(health_store::active)), before);
    EXPECT_FALSE(scope->admitted());
}
TEST_F(RaucHealthWindowBootstrap, ChangedActivationSourceAfterBankSyncLeavesHeadUncommitted) {
    reserve_and_activate();
    ASSERT_TRUE(scope && reserved && activation_source);
    const auto before = file_test::get(storage_root.path / std::string(health_store::active));
    const auto initial = activation_source->logical_records();
    const HealthFixture health(installed, Slot::b, 33, 5);
    const auto context = install::Json::parse(health.health_intent).at("context");
    const auto admission = install::Json{{"format", "sbk.edge.native-health-admission"}, {"version", 1},
        {"native_sha256", context.at("native_admission_sha256")}, {"admission", context.at("admission")}}.dump();
    bool changed = false;
    EXPECT_THROW(bind([&](health_store::CommitStep step) {
        if (step == health_store::CommitStep::bank_synced) {
            changed = activation_source->publish("health-admission-21000000000000000000000000000000.json", admission, {}, {});
        }
    }), std::exception);
    EXPECT_TRUE(changed);
    EXPECT_NE(activation_source->logical_records(), initial);
    EXPECT_EQ(file_test::get(storage_root.path / std::string(health_store::active)), before);
}
TEST_F(RaucHealthWindowBootstrap, StartupExpiresBetweenPreparedHeadAndExchange) {
    reserve_and_activate();
    ASSERT_TRUE(scope && reserved && activation_source);
    const auto before = file_test::get(storage_root.path / std::string(health_store::active));
    bool prepared = false;
    bool exchanging = false;
    EXPECT_THROW(bind([&](health_store::CommitStep step) {
        if (step == health_store::CommitStep::preparation_finished) {
            prepared = true;
            owner_clock->offset += 30000;
        }
        if (step == health_store::CommitStep::before_first_exchange) { exchanging = true; }
    }), std::runtime_error);
    EXPECT_TRUE(prepared);
    EXPECT_FALSE(exchanging);
    EXPECT_EQ(file_test::get(storage_root.path / std::string(health_store::active)), before);
}
TEST_F(RaucHealthWindowBootstrap, OwnerRevokedAtExchangeLeavesHeadUncommitted) {
    reserve_and_activate();
    ASSERT_TRUE(scope && reserved && activation_source);
    const auto before = file_test::get(storage_root.path / std::string(health_store::active));
    bool revoked = false;
    EXPECT_THROW(bind([&](health_store::CommitStep step) {
        if (step == health_store::CommitStep::before_first_exchange) {
            record_owner->stop();
            revoked = true;
        }
    }), std::runtime_error);
    EXPECT_TRUE(revoked);
    EXPECT_EQ(file_test::get(storage_root.path / std::string(health_store::active)), before);
}
TEST_F(RaucHealthWindowBootstrap, StopAtExchangeLeavesHeadUncommitted) {
    reserve_and_activate();
    ASSERT_TRUE(scope && reserved && activation_source);
    const auto before = file_test::get(storage_root.path / std::string(health_store::active));
    EXPECT_THROW(bind([&](health_store::CommitStep step) {
        if (step == health_store::CommitStep::before_first_exchange) { cancelled.request_stop(); }
    }), std::runtime_error);
    EXPECT_TRUE(cancelled.stop_requested());
    EXPECT_EQ(file_test::get(storage_root.path / std::string(health_store::active)), before);
}
TEST_F(RaucHealthWindowBootstrap, ResetMutationAfterPreparationLeavesHeadUncommitted) {
    reserve_and_activate();
    ASSERT_TRUE(scope && reserved && activation_source);
    namespace update = sbk::edge::update;
    namespace storage = sbk::edge::storage;
    const auto before = file_test::get(storage_root.path / std::string(health_store::active));
    const auto observation = metadata_owner->inspect({}, update::RootMetadataRead::read_only);
    ASSERT_TRUE(observation.selection);
    auto selection = observation.selection->selections();
    ++selection.revision;
    auto target = std::ranges::find(selection.slots, std::string("slot-b"), &storage::ConfigBranchSlotSelection::slot);
    ASSERT_NE(target, selection.slots.end());
    ++target->reset_generation;
    target->reset_epoch = file_test::identifier(99);
    const auto encoded = storage::encode_config_branch_selections(selection);
    ASSERT_TRUE(encoded);
    EXPECT_THROW(bind([&](health_store::CommitStep step) {
        if (step == health_store::CommitStep::before_first_exchange) {
            file_test::put(selection_root.path / "selection.json", *encoded);
        }
    }), std::runtime_error);
    EXPECT_EQ(file_test::get(storage_root.path / std::string(health_store::active)), before);
}
TEST_F(RaucHealthWindowBootstrap, SyncFailureAfterExchangeIsIndeterminateAndReopensTheCommittedHead) {
    reserve_and_activate();
    ASSERT_TRUE(scope && reserved && activation_source);
    const auto source = activation_source->logical_records();
    try {
        bind([&](health_store::CommitStep step) {
            if (step == health_store::CommitStep::head_exchanged) { io->fail_directory_sync = true; }
        });
        FAIL() << "expected directory sync failure";
    } catch (const std::runtime_error& error) {
        EXPECT_TRUE(std::string_view(error.what()).starts_with("health storage first head indeterminate"));
    }
    EXPECT_FALSE(io->fail_directory_sync);
    reopen_owned();
    ASSERT_TRUE(publisher);
    EXPECT_EQ(publisher->logical_records(), source);
}
TEST_F(RaucHealthWindowBootstrap, PreparedHeadHasNoPublicationAndCanBeRederivedAfterTampering) {
    reserve_and_activate();
    ASSERT_TRUE(scope && reserved && activation_source);
    const auto expected = activation_source->logical_records();
    const auto before = file_test::get(storage_root.path / std::string(health_store::active));
    auto* const store = reserved.get();
    bool changed = false;
    EXPECT_THROW(bind([&](health_store::CommitStep step) {
        if (step == health_store::CommitStep::preparation_finished) {
            EXPECT_FALSE(store->selected(scope->operation()));
            EXPECT_THROW(store->publish({}, health_window::Publisher::initial(expected, installed.installed),
                scope->operation()), std::runtime_error);
        }
        if (step == health_store::CommitStep::before_first_exchange) {
            const auto staged = storage_root.path / std::string(health_store::stage);
            std::fstream file(staged, std::ios::in | std::ios::out | std::ios::binary);
            file.put('X');
            file.close();
            ASSERT_TRUE(file);
            changed = true;
        }
    }), std::runtime_error);
    EXPECT_TRUE(changed);
    EXPECT_EQ(file_test::get(storage_root.path / std::string(health_store::active)), before);
    reserved = std::make_unique<health_window::Store>(storage_root.path, installed.installed, scope->operation(), io);
    ASSERT_FALSE(reserved->selected(scope->operation()));
    bind();
    ASSERT_TRUE(publisher);
    EXPECT_EQ(publisher->logical_records(), expected);
}
TEST_F(RaucHealthWindowBootstrap, ActivationFromAnotherRootSessionCannotBindEvenWithIdenticalBytes){
    reserve_and_activate();ASSERT_TRUE(scope&&reserved&&activation_source);
    const auto source=activation_source->logical_records();const auto before=file_test::get(storage_root.path/std::string(health_store::active));
    file_test::TempRoot foreign_root;sbk::edge::update::RootJobRecordStore foreign_owner(file_test::files(foreign_root.path));
    const auto foreign=foreign_owner.create(record_session->request());ASSERT_TRUE(foreign.session);
    const auto rows=record_session->capture(1024U*1024U);ASSERT_TRUE(rows.ok());
    for(std::size_t i=0;i<rows.records.size();++i){
        if(rows.records[i].state==sbk::edge::update::RootJobRecordState::complete_bytes){
            ASSERT_TRUE(foreign.session->put(record_session->request().records[i].key,rows.records[i].payload).ok());
        }
    }
    auto other=std::make_shared<sbk::edge::rauc_journal_slots::Publisher>(foreign.session,directory.get(),lease.get(),installed.installed,false,::geteuid(),::getegid());
    ASSERT_EQ(other->logical_records(),source);EXPECT_FALSE(scope->owns_records(foreign.session));
    EXPECT_THROW(health_window::Publisher::bootstrap_reserved(scope,directory.get(),lease.get(),std::move(reserved),
        installed.installed,*other,::geteuid(),::getegid()),std::exception);
    EXPECT_EQ(file_test::get(storage_root.path/std::string(health_store::active)),before);
}
TEST_F(RaucHealthWindowBootstrap, ReopenedReadOnlyViewRequiresExactActivationAndCannotPublishOrCompact){
    reserve_and_activate();ASSERT_TRUE(scope&&reserved&&activation_source);
    auto activation_records=activation_source->logical_records();
    bind();ASSERT_TRUE(publisher);
    const HealthFixture health(installed,Slot::b,33,5);ASSERT_TRUE(admit(health));const auto good=confirm(health);
    const auto before=file_test::get(storage_root.path/std::string(health_store::active));
    publisher.reset();
    const auto open_reader=[&] {
        auto store=std::make_unique<health_window::Store>(storage_root.path,installed.installed,operation(),io);
        return health_window::Publisher::open_read_only(directory.get(),lease.get(),std::move(store),installed.installed,
            activation_records,::geteuid(),::getegid());
    };
    publisher=open_reader();
    EXPECT_TRUE(publisher->health_window_storage());EXPECT_EQ(history().latest_good()->bytes,good.bytes);
    EXPECT_THROW(admit(health),std::exception);
    EXPECT_THROW(publisher->check_completion_capacity(),std::exception);
    EXPECT_THROW(publisher->compact(operation()),std::exception);
    publisher.reset();
    activation_records.at(journal::Leaf{installed.installed.generation,journal::Kind::activation_receipt}.name())+=' ';
    EXPECT_THROW(open_reader(),std::exception);
    EXPECT_EQ(file_test::get(storage_root.path/std::string(health_store::active)),before);
}
TEST_F(RaucRollingHealthPublisher, PreEffectReservationRetriesOnlyTheVirginStoreAndExactFinalIntent){
    using Store = health_window::Store;
    constexpr auto retry = Store::Reservation::allow_virgin_retry;
    file_test::files(storage_root.path).reset();
    auto reserved = Store::create(storage_root.path, installed.installed, operation(), io, retry);
    reserved->check_virgin(operation());
    const auto original = physical_inodes();
    const auto allocations = io->allocations;
    reserved.reset();
    auto different = installed.installed;
    different.nor_before.sector_sha256 = digest('f');
    ASSERT_NE(different, installed.installed);
    EXPECT_THROW(Store::create(storage_root.path, different, operation(), io, retry), std::exception);
    reserved = Store::create(storage_root.path, installed.installed, operation(), io, retry);
    EXPECT_EQ(physical_inodes(), original);
    EXPECT_EQ(io->allocations, allocations);
    const HealthFixture sample(installed, installed.installed.target, 33, 5);
    const auto evidence = health_checkpoint_payload(installed, sample);
    const auto initial = health_window::Publisher::initial(evidence.witnesses, installed.installed);
    EXPECT_THROW(reserved->publish({}, initial, operation(), [](health_store::CommitStep step) {
        if (step == health_store::CommitStep::bank_synced) { throw std::runtime_error("cut before head"); }
    }), std::exception);
    reserved.reset();
    EXPECT_THROW(Store::create(storage_root.path, installed.installed, operation(), io, retry), std::exception);
    const Store recovery(storage_root.path, installed.installed, operation(), io);
    EXPECT_FALSE(recovery.head());
    EXPECT_EQ(physical_inodes(), original);
}
class RaucHealthWindowBootstrapCut:public RaucHealthWindowBootstrap,public ::testing::WithParamInterface<health_store::CommitStep>{};
TEST_P(RaucHealthWindowBootstrapCut, InterruptedFirstCommitOnlyReopensTheActiveHeadAndPreservesActivation){
    reserve_and_activate();ASSERT_TRUE(scope&&reserved&&activation_source);
    const auto source=activation_source->logical_records();const auto originals=physical_inodes();
    const bool committed=GetParam()==health_store::CommitStep::head_exchanged||GetParam()==health_store::CommitStep::directory_synced;
    try {
        bind([&](health_store::CommitStep step) { if (step == GetParam()) { throw std::runtime_error("lost bootstrap reply"); } });
        FAIL() << "expected simulated cut";
    } catch (const std::runtime_error& error) {
        EXPECT_EQ(std::string_view(error.what()).starts_with("health storage first head indeterminate"), committed);
    }
    reserved=std::make_unique<health_window::Store>(storage_root.path,installed.installed,scope->operation(),io);
    EXPECT_EQ(reserved->head().has_value(),committed);
    if(committed){
        EXPECT_THROW(bind(),std::exception);reopen_owned();
    }else{EXPECT_FALSE(reserved->selected(scope->operation()));bind();}
    ASSERT_TRUE(publisher);EXPECT_EQ(publisher->logical_records(),source);EXPECT_EQ(activation_source->logical_records(),source);
    EXPECT_EQ(physical_inodes(),originals);EXPECT_TRUE(inspect().install->pending);
}
INSTANTIATE_TEST_SUITE_P(FirstCommitBoundaries,RaucHealthWindowBootstrapCut,::testing::Values(health_store::CommitStep::bank_synced,
    health_store::CommitStep::head_staged,health_store::CommitStep::head_exchanged,health_store::CommitStep::directory_synced));

class RaucRollingForeground : public RaucHealthWindowBootstrap {
protected:
    health_window::Records activation;
    unsigned staging_checks{}, authorization_checks{};
    std::function<void()> after_authorization;

    void start_foreground(bool measure_fallback = false) {
        reserve_and_activate();
        ASSERT_TRUE(scope && reserved && activation_source);
        bind();
        activation = activation_source->logical_records();
        reopen_read_only();
        publisher->bind_fixture_foreground(health_window::Publisher::StorageOnlyLab::explicit_fixture,
            [&](const auto&) {
                ++staging_checks;
                if (!scope->admitted()) { throw std::runtime_error("fixture session no longer admitted"); }
            }, [&](const auto&) {
                ++authorization_checks;
                scope->check();
                if (activation_source->logical_records() != activation) { throw std::runtime_error("fixture activation changed"); }
                if (after_authorization) { after_authorization(); }
            }, measure_fallback);
    }

    void reopen_read_only() {
        publisher.reset();
        auto store = std::make_unique<health_window::Store>(storage_root.path, installed.installed, operation(), io);
        publisher = health_window::Publisher::open_read_only(directory.get(), lease.get(), std::move(store),
            installed.installed, activation, ::geteuid(), ::getegid());
    }

    void mutate_reset() {
        namespace update = sbk::edge::update;
        namespace storage = sbk::edge::storage;
        const auto observation = metadata_owner->inspect({}, update::RootMetadataRead::read_only);
        ASSERT_TRUE(observation.selection);
        auto selection = observation.selection->selections();
        ++selection.revision;
        auto target = std::ranges::find(selection.slots, std::string("slot-b"), &storage::ConfigBranchSlotSelection::slot);
        ASSERT_NE(target, selection.slots.end());
        ++target->reset_generation;
        target->reset_epoch = file_test::identifier(99);
        const auto encoded = storage::encode_config_branch_selections(selection);
        ASSERT_TRUE(encoded);
        file_test::put(selection_root.path / "selection.json", *encoded);
    }

    void mutate_activation(const HealthFixture& health) {
        const auto context = install::Json::parse(health.health_intent).at("context");
        const auto row = install::Json{{"format", "sbk.edge.native-health-admission"}, {"version", 1},
            {"native_sha256", context.at("native_admission_sha256")}, {"admission", context.at("admission")}}.dump();
        ASSERT_TRUE(activation_source->publish("health-admission-21000000000000000000000000000000.json", row, {}, {}));
    }

    void corrupt(std::string_view name, std::streamoff offset = 0) {
        std::fstream file(storage_root.path / name, std::ios::in | std::ios::out | std::ios::binary);
        file.seekp(offset);
        file.put('X');
        file.close();
        ASSERT_TRUE(file);
    }

    void prepare_grant(const HealthFixture& health, bool with_plan = true) {
        ASSERT_TRUE(admit(health));
        const auto intent = install::Json::parse(health.health_intent);
        ASSERT_EQ(plans().publish_intent(intent), journal::Begin::published);
        if (with_plan) {
            ASSERT_EQ(plans().prepare_native(intent, nor::health_preimage_stamp(health.before_sector, {health.running}),
                health.nor, health.running), journal::Begin::published);
        }
    }
};

TEST_F(RaucRollingForeground, ForegroundDiagnosticsIdentifyTheLastPassedGuardAndBoundOutput) {
    namespace recovery=sbk::edge::rauc_health_window_recovery;
    using sbk::edge::platform::linux::ReleaseFilesError;
    start_foreground();
    const auto original=scope->operation();
    owner_clock->offset+=30000;
    cancelled.request_stop();
    unsigned failures{};
    for(unsigned attempt=0;attempt!=17U;++attempt){
        testing::internal::CaptureStderr();
        try {
            recovery::ForegroundDiagnostic diagnostic(original,sbk::edge::rauc_config_branch_writer::ReleaseBoot::fallback,failures);
            diagnostic.checking("activation");
            diagnostic.require(true,"activation fixture");
            diagnostic.checking("boot_capture");
            diagnostic.require(false,"failed boot fixture",ReleaseFilesError::window_closed);
            ADD_FAILURE()<<"an expired guard must throw";
        } catch (const std::runtime_error& error) { EXPECT_STREQ(error.what(),"failed boot fixture"); }
        const auto line=testing::internal::GetCapturedStderr();
        if(attempt<16U){
            EXPECT_NE(line.find("phase=boot_capture code=5"),std::string::npos);
            EXPECT_NE(line.find("open=0 stop=1 role=fallback last_passed=activation"),std::string::npos);
        }else{ EXPECT_TRUE(line.empty()); }
    }
    EXPECT_EQ(failures,16U);
}

TEST_F(RaucRollingForeground, FallbackTimingReportsPreparedPlanAndGrantCutAfterWriteScope) {
    start_foreground(true);
    const HealthFixture health(installed, Slot::b, 33, 5);
    const auto original=scope->operation();
    auto writes=publisher->scope_write(original);
    testing::internal::CaptureStderr();
    prepare_grant(health);
    EXPECT_NO_THROW(publisher->check_prepared_grant(original,health.operation,health.boot,health.running,health.health_intent,
        [](const auto&) {}));
    const auto during=testing::internal::GetCapturedStderr();
    EXPECT_EQ(during.find("rolling fallback timing"),std::string::npos);
    testing::internal::CaptureStderr();
    writes.reset();
    const auto after=testing::internal::GetCapturedStderr();
    std::size_t offset=0;
    for(const char* phase:{"plan_source","plan_snapshot","plan_stage","plan_predecessor","plan_encode_verify",
            "plan_resources","plan_bank_write_sync","plan_bank_readback","plan_bank_synced","plan_head_staged",
            "plan_exchange_source","plan_exchange_authorized","plan_head_exchanged","plan_directory_synced",
            "plan_published","grant_entry","grant_snapshot","grant_plan","grant_native","grant_foreground",
            "grant_journal","grant_head","grant_storage","grant_deadline","grant_verified"}) {
        const auto found=after.find(std::string("phase=")+phase+" duration_us=",offset);
        EXPECT_NE(found,std::string::npos)<<phase;
        if(found!=std::string::npos){offset=found+1;}
    }
    EXPECT_LT(after.size(),4096U);
    EXPECT_EQ(after.find(health.operation),std::string::npos);
    EXPECT_EQ(after.find(health.boot),std::string::npos);

    testing::internal::CaptureStderr();
    EXPECT_THROW([&] {
        const auto failing=publisher->scope_write(original);
        publisher->check_prepared_grant(original,health.operation,health.boot,health.running,health.health_intent,
            [&](const auto&) { cancelled.request_stop(); });
    }(),std::runtime_error);
    const auto failed=testing::internal::GetCapturedStderr();
    EXPECT_NE(failed.find("unwind=1"),std::string::npos);
    EXPECT_EQ(failed.find("phase=grant_verified"),std::string::npos);
}

TEST_F(RaucRollingForeground, DurableIntentPlanAndReceiptUseTwoFullChecksPerAppend) {
    start_foreground();
    const HealthFixture health(installed, Slot::b, 33, 5);
    const auto intent = install::Json::parse(health.health_intent);
    const auto prefix = "healthy-" + health.operation + '-';
    const auto writes = publisher->scope_write(scope->operation());
    ASSERT_TRUE(admit(health));
    EXPECT_EQ(authorization_checks, 2U);
    EXPECT_EQ(staging_checks, 4U);
    (void)plans().publish_intent(intent);
    const auto after_intent = publisher->logical_records();
    EXPECT_EQ(after_intent.at(prefix + "intent.json"), health.health_intent);
    EXPECT_FALSE(after_intent.contains(plan_store::name(health.operation)));
    EXPECT_FALSE(after_intent.contains(prefix + "receipt.json"));
    EXPECT_EQ(authorization_checks, 4U);
    (void)plans().prepare_native(intent, nor::health_preimage_stamp(health.before_sector, {health.running}), health.nor, health.running);
    const auto after_plan = publisher->logical_records();
    EXPECT_TRUE(after_plan.contains(plan_store::name(health.operation)));
    EXPECT_FALSE(after_plan.contains(prefix + "receipt.json"));
    EXPECT_EQ(authorization_checks, 6U);
    (void)plans().publish_receipt(install::Json::parse(health_plan::expected_receipt(health.health_intent)));
    EXPECT_EQ(publisher->logical_records().at(prefix + "receipt.json"), health_plan::expected_receipt(health.health_intent));
    EXPECT_EQ(authorization_checks, 8U);
    EXPECT_EQ(staging_checks, 16U);
}

enum class ForegroundFault { revoke, reset, reader, activation, candidate, predecessor, expiry, stop };
enum class ForegroundRecord { admission, plan };
class RaucRollingForegroundCut : public RaucRollingForeground,
    public ::testing::WithParamInterface<std::tuple<unsigned, ForegroundFault, ForegroundRecord>> {};

TEST_P(RaucRollingForegroundCut, InvalidatedSourceCannotPromoteStagedHead) {
    start_foreground();
    const HealthFixture health(installed, Slot::b, 33, 5);
    const auto [file_sync, fault, record] = GetParam();
    const auto writes = publisher->scope_write(scope->operation());
    if (record == ForegroundRecord::plan) { prepare_grant(health, false); }
    const auto active = storage_root.path / health_store::active;
    const auto before = file_test::get(active);
    struct stat original{}, current{};
    ASSERT_EQ(::stat(active.c_str(), &original), 0);
    unsigned synced = 0;
    bool injected = false;
    io->after_sync = [&](bool directory) {
        if (directory || ++synced != file_sync) { return; }
        injected = true;
        switch (fault) {
        case ForegroundFault::revoke: record_owner->stop(); break;
        case ForegroundFault::reset: mutate_reset(); break;
        case ForegroundFault::reader: {
            const auto path = slot_b.path / sbk::edge::root_reader_source::metadata_path;
            file_test::put(path, file_test::get(path) + " ");
            break;
        }
        case ForegroundFault::activation: mutate_activation(health); break;
        case ForegroundFault::candidate: corrupt(health_store::banks[1]); break;
        case ForegroundFault::predecessor: corrupt(health_store::active); break;
        case ForegroundFault::expiry: owner_clock->offset += 30000; break;
        case ForegroundFault::stop: cancelled.request_stop(); break;
        }
    };
    if (record == ForegroundRecord::plan) {
        const auto intent = install::Json::parse(health.health_intent);
        EXPECT_THROW(plans().prepare_native(intent, nor::health_preimage_stamp(health.before_sector, {health.running}),
            health.nor, health.running), std::exception);
    } else {
        EXPECT_THROW(admit(health), std::exception);
    }
    io->after_sync = {};
    EXPECT_TRUE(injected);
    ASSERT_EQ(::stat(active.c_str(), &current), 0);
    EXPECT_EQ(current.st_ino, original.st_ino);
    if (fault != ForegroundFault::predecessor) { EXPECT_EQ(file_test::get(active), before); }
}

INSTANTIATE_TEST_SUITE_P(BankAndHeadSync, RaucRollingForegroundCut, ::testing::Combine(::testing::Values(1U, 2U),
    ::testing::Values(ForegroundFault::revoke, ForegroundFault::reset, ForegroundFault::reader, ForegroundFault::activation,
        ForegroundFault::candidate, ForegroundFault::predecessor, ForegroundFault::expiry, ForegroundFault::stop),
    ::testing::Values(ForegroundRecord::admission, ForegroundRecord::plan)));

TEST_F(RaucRollingForeground, DirectorySyncFailureAfterExchangeIsIndeterminateAndReopensTheSelectedRecord) {
    start_foreground();
    const HealthFixture health(installed, Slot::b, 33, 5);
    unsigned synced = 0;
    io->after_sync = [&](bool directory) { if (!directory && ++synced == 2) { io->fail_directory_sync = true; } };
    {
        const auto writes = publisher->scope_write(scope->operation());
        try {
            (void)admit(health);
            FAIL() << "expected indeterminate exchange";
        } catch (const std::runtime_error& error) {
            EXPECT_TRUE(std::string_view(error.what()).starts_with("rolling health publication indeterminate"));
        }
    }
    EXPECT_FALSE(io->fail_directory_sync);
    io->after_sync = {};
    auto boot = health.boot;
    std::erase(boot, '-');
    reopen_read_only();
    EXPECT_TRUE(publisher->logical_records().contains("health-admission-" + boot + ".json"));
    EXPECT_THROW(admit(health), std::runtime_error);
}

TEST_F(RaucRollingForeground, ProcessExitAfterExchangeAndDirectorySyncReopensWithoutReplayingTheWrite) {
    start_foreground();
    const HealthFixture health(installed, Slot::b, 33, 5);
    const auto child = ::fork();
    ASSERT_GE(child, 0);
    if (child == 0) {
        io->after_sync = [](bool directory) { if (directory) { ::_exit(86); } };
        try {
            const auto writes = publisher->scope_write(scope->operation());
            (void)admit(health);
        } catch (...) { ::_exit(87); }
        ::_exit(88);
    }
    int status{};
    pid_t waited{};
    do { waited = ::waitpid(child, &status, 0); } while (waited < 0 && errno == EINTR);
    ASSERT_EQ(waited, child);
    ASSERT_TRUE(WIFEXITED(status));
    ASSERT_EQ(WEXITSTATUS(status), 86);
    auto boot = health.boot;
    std::erase(boot, '-');
    reopen_read_only();
    EXPECT_TRUE(publisher->logical_records().contains("health-admission-" + boot + ".json"));
    EXPECT_THROW(admit(health), std::runtime_error);
}

TEST_F(RaucRollingForeground, IntentWithoutPlanReopensWithoutAReceiptOrPermissionToRecoverAnEffect) {
    start_foreground();
    const HealthFixture health(installed, Slot::b, 33, 5);
    {
        const auto writes = publisher->scope_write(scope->operation());
        ASSERT_TRUE(admit(health));
        (void)plans().publish_intent(install::Json::parse(health.health_intent));
    }
    reopen_read_only();
    const auto records = publisher->logical_records();
    const auto prefix = "healthy-" + health.operation + '-';
    EXPECT_EQ(records.at(prefix + "intent.json"), health.health_intent);
    EXPECT_FALSE(records.contains(plan_store::name(health.operation)));
    EXPECT_FALSE(records.contains(prefix + "receipt.json"));
    EXPECT_THROW(plans().publish_receipt(install::Json::parse(health_plan::expected_receipt(health.health_intent))), std::runtime_error);
    EXPECT_THROW(plans().recover(health.operation, planned_observation(health, health.before_sector, health.boot), true), std::runtime_error);
    EXPECT_FALSE(plans().outcome(health.operation));
    EXPECT_FALSE(history().latest_good());
}

TEST_F(RaucRollingForeground, PreparedGrantSharesOneViewAndRechecksTheBankBeforeDispatch) {
    start_foreground();
    const HealthFixture health(installed, Slot::b, 33, 5);
    const auto original = scope->operation();
    const auto writes = publisher->scope_write(original);
    prepare_grant(health);
    const auto before = io->bank_reads;
    const auto current = inspect();
    publisher->check_health_completion_capacity(health.operation);
    const auto separate_reads = io->bank_reads - before;
    struct Dispatch { unsigned count{}; std::string sector; } result{0, health.before_sector};
    const auto before_shared = io->bank_reads;
    publisher->check_prepared_grant(original, health.operation, health.boot, health.running, health.health_intent,
        [&](const auto& snapshot) {
            ASSERT_EQ(snapshot.facts.size(), current.facts.size());
            for (std::size_t i = 0; i < snapshot.facts.size(); ++i) {
                EXPECT_EQ(snapshot.facts[i].id, current.facts[i].id);
                EXPECT_EQ(snapshot.facts[i].present, current.facts[i].present);
            }
            ASSERT_TRUE(snapshot.install);
            EXPECT_TRUE(snapshot.install->pending);
            EXPECT_THROW(publisher->compact(original), std::runtime_error);
            EXPECT_EQ(result.sector, health.before_sector);
        });
    EXPECT_EQ(io->bank_reads - before_shared, 2U);
    EXPECT_LT(io->bank_reads - before_shared, separate_reads);
    (void)std::printf("Prepared grant bank reads: shared=%u separate_reader_capacity=%u\n",
        io->bank_reads - before_shared, separate_reads);
    ++result.count;
    result.sector = health.sector;
    EXPECT_EQ(result.count, 1U);
    EXPECT_EQ(result.sector, health.sector);
}

TEST_F(RaucRollingForeground, CompactedPredecessorAppendMatchesFullReplayAndRequiresExactAnchor) {
    start_foreground();
    const auto writes = publisher->scope_write(scope->operation());
    const auto read_selected = [&] {
        const auto head = health_store::decode_head(health_store::unframe(
            file_test::get(storage_root.path/health_store::active), health_window::Store::head_magic, health_store::small_bytes).value());
        const auto bytes = health_store::unframe(file_test::get(storage_root.path/health_store::banks.at(head.bank)),
            health_window::Store::bank_magic, health_window::Store::bank_bytes).value();
        return health_window::verify(bytes,{head.revision,head.sha256},installed.installed);
    };
    const HealthFixture first(installed, Slot::b, 33, 5);
    ASSERT_TRUE(admit(first));
    const auto first_good = confirm(first);
    ASSERT_TRUE(publisher->compact(scope->operation()).changed);
    HealthFixture cold(installed, Slot::b, 34, 5);
    auto trial = slots::variables(first.sector);
    trial.at("BOOT_B_LEFT") = "2";
    rebase_health(cold,trial);
    ASSERT_TRUE(admit(cold));
    const auto before = read_selected();
    ASSERT_NE(before.anchor(),nullptr);
    const auto intent = install::Json::parse(cold.health_intent);
    ASSERT_EQ(plans().publish_intent(intent),journal::Begin::published);
    const auto committed_intent = read_selected();
    ASSERT_EQ(plans().prepare_native(intent,nor::health_preimage_stamp(cold.before_sector,{cold.running}),
        cold.nor,cold.running),journal::Begin::published);
    const auto committed_plan = read_selected();
    const auto bytes = health_window::encode(committed_plan.payload());
    const auto reused = health_window::Model::verify_append(bytes,{committed_plan.payload().revision,committed_plan.sha256()},
        installed.installed,committed_intent);
    EXPECT_EQ(reused.anchor(),committed_intent.anchor());
    EXPECT_NE(reused.anchor(),committed_plan.anchor());
    EXPECT_EQ(reused.records(),committed_plan.records());
    EXPECT_EQ(reused.inventory().sha256,committed_plan.inventory().sha256);
    EXPECT_EQ(reused.state().entries,committed_plan.state().entries);
    EXPECT_EQ(reused.state().durable_entries(),committed_plan.state().durable_entries());
    EXPECT_EQ(reused.state().staging,committed_plan.state().staging);
    EXPECT_EQ(reused.state().fallback_pending,committed_plan.state().fallback_pending);
    EXPECT_EQ(reused.state().fallback_attempts,committed_plan.state().fallback_attempts);
    EXPECT_EQ(reused.state().latest_good->bytes,first_good.bytes);
    EXPECT_EQ(reused.state().latest_good->bytes,committed_plan.state().latest_good->bytes);
    EXPECT_EQ(reused.inventory().install->pending,committed_plan.inventory().install->pending);
    EXPECT_NO_THROW(health_window::verify_successor(committed_intent,reused));
    EXPECT_THROW(health_window::Model::verify_append(bytes,{committed_plan.payload().revision,committed_plan.sha256()},
        installed.installed,before),std::runtime_error);
    auto changed = committed_plan.payload();
    changed.checkpoint.back() = ' ';
    const auto changed_bytes = health_window::encode(changed);
    EXPECT_THROW(health_window::Model::verify_append(changed_bytes,{changed.revision,install::record::sha(changed_bytes)},
        installed.installed,committed_intent),std::runtime_error);
    EXPECT_NO_THROW(publisher->check_prepared_grant(scope->operation(),cold.operation,cold.boot,cold.running,cold.health_intent,
        [](const auto&) {}));
}

TEST_F(RaucRollingForeground, VirginAnchorAndFallbackReplayPreserveNonWitnessQuotaCount) {
    start_foreground(true);
    const auto writes=publisher->scope_write(scope->operation());
    const auto read_selected=[&] {
        const auto head=health_store::decode_head(health_store::unframe(
            file_test::get(storage_root.path/health_store::active),health_window::Store::head_magic,health_store::small_bytes).value());
        const auto bytes=health_store::unframe(file_test::get(storage_root.path/health_store::banks.at(head.bank)),
            health_window::Store::bank_magic,health_window::Store::bank_bytes).value();
        return health_window::verify(bytes,{head.revision,head.sha256},installed.installed);
    };
    const HealthFixture first(installed,Slot::b,33,5);
    ASSERT_TRUE(admit(first));
    const auto prior=read_selected();
    ASSERT_EQ(prior.anchor(),nullptr);
    const auto intent=install::Json::parse(first.health_intent);
    ASSERT_EQ(plans().publish_intent(intent),journal::Begin::published);
    const auto current=read_selected();
    const auto encoded=health_window::encode(current.payload());
    const auto shared=health_window::Model::verify_append(encoded,{current.payload().revision,current.sha256()},installed.installed,prior);
    ASSERT_EQ(shared.anchor(),nullptr);
    EXPECT_EQ(shared.state().entries,current.state().entries);
    EXPECT_EQ(shared.state().durable_entries(),current.state().durable_entries());
    EXPECT_EQ(shared.inventory().sha256,current.inventory().sha256);
    EXPECT_EQ(shared.inventory().install->pending,current.inventory().install->pending);
    EXPECT_EQ(shared.state().entries,9U); // Six activation witnesses, lock, admission and intent.
    auto malformed=current.payload();
    malformed.records.at("healthy-"+first.operation+"-intent.json")="{}";
    const auto bad=health_window::encode(malformed);
    EXPECT_THROW(health_window::Model::verify_append(bad,{malformed.revision,install::record::sha(bad)},
        installed.installed,prior),std::runtime_error);
}

enum class PreparedGrantFault { missing, wrong_operation, different_intent, terminal, head_during_read, bank_during_read,
    head_at_cut, bank_at_cut, revoke, stop, expiry, requester_exit, reader, head_padding_at_cut, bank_padding_at_cut,
    bank_extent_at_cut, stop_at_readback, expiry_at_readback };
class RaucPreparedGrantDenied : public RaucRollingForeground, public ::testing::WithParamInterface<PreparedGrantFault> {};

TEST_P(RaucPreparedGrantDenied, ChangedBindingCannotDispatchOrChangeNor) {
    start_foreground();
    const HealthFixture health(installed, Slot::b, 33, 5);
    const auto original = scope->operation();
    const auto writes = publisher->scope_write(original);
    const auto fault = GetParam();
    prepare_grant(health, fault != PreparedGrantFault::missing);
    if (fault == PreparedGrantFault::terminal) {
        ASSERT_EQ(plans().publish_receipt(install::Json::parse(health_plan::expected_receipt(health.health_intent))), journal::Begin::published);
    }
    const auto operation = fault == PreparedGrantFault::wrong_operation ? std::string(32, 'e') : health.operation;
    const auto exact_intent = fault == PreparedGrantFault::different_intent ? health.health_intent + ' ' : health.health_intent;
    auto nor_sector = health.before_sector;
    unsigned dispatches = 0;
    if (fault == PreparedGrantFault::head_at_cut || fault == PreparedGrantFault::bank_at_cut) {
        after_authorization = [&] { corrupt(fault == PreparedGrantFault::head_at_cut ? health_store::active : health_store::banks[1]); };
    }
    if (fault == PreparedGrantFault::head_padding_at_cut || fault == PreparedGrantFault::bank_padding_at_cut) {
        after_authorization = [&] {
            if (fault==PreparedGrantFault::head_padding_at_cut) { corrupt(health_store::active,health_store::small_bytes-1); }
            else { corrupt(health_store::banks[1],health_window::Store::bank_bytes-1); }
        };
    }
    if (fault == PreparedGrantFault::bank_extent_at_cut) {
        after_authorization = [&] {
            const journal::Fd bank(::open((storage_root.path/health_store::banks[1]).c_str(),O_RDWR|O_CLOEXEC));
            ASSERT_GE(bank.get(),0);
            constexpr auto block = 4096;
            constexpr auto offset = (health_window::Store::bank_bytes / block - 2) * block;
            ASSERT_EQ(::fallocate(bank.get(),FALLOC_FL_PUNCH_HOLE|FALLOC_FL_KEEP_SIZE,offset,block),0);
        };
    }
    bool hit_readback = false;
    if (fault == PreparedGrantFault::stop_at_readback || fault == PreparedGrantFault::expiry_at_readback) {
        after_authorization = [&] {
            io->after_bank_read = [&] {
                hit_readback = true;
                if (fault==PreparedGrantFault::stop_at_readback) { cancelled.request_stop(); }
                else { owner_clock->offset += 30000; }
            };
        };
    }
    const auto check = [&] {
        publisher->check_prepared_grant(original, operation, health.boot, health.running, exact_intent, [&](const auto&) {
            switch (fault) {
            case PreparedGrantFault::head_during_read: corrupt(health_store::active); break;
            case PreparedGrantFault::bank_during_read: corrupt(health_store::banks[1]); break;
            case PreparedGrantFault::revoke: record_owner->stop(); break;
            case PreparedGrantFault::stop: cancelled.request_stop(); break;
            case PreparedGrantFault::expiry: owner_clock->offset += 30000; break;
            case PreparedGrantFault::reader: {
                const auto path = slot_b.path / sbk::edge::root_reader_source::metadata_path;
                file_test::put(path, file_test::get(path) + " ");
                break;
            }
            case PreparedGrantFault::requester_exit: {
                int ends[2]{};
                if (::pipe2(ends, O_CLOEXEC)) { throw std::logic_error("requester fixture pipe"); }
                journal::Fd child_gate(ends[0]), parent_gate(ends[1]);
                const auto child = ::fork();
                if (child == 0) {
                    parent_gate.reset();
                    char byte{};
                    ssize_t count{};
                    do { count = ::read(child_gate.get(), &byte, 1); } while (count < 0 && errno == EINTR);
                    ::_exit(count == 0 ? 0 : 1);
                }
                if (child < 0) { throw std::logic_error("requester fixture fork"); }
                child_gate.reset();
                journal::Fd pidfd(static_cast<int>(::syscall(SYS_pidfd_open, child, 0)));
                pollfd alive{pidfd.get(), POLLIN, 0};
                const bool admitted = pidfd.get() >= 0 && ::poll(&alive, 1, 0) == 0;
                parent_gate.reset();
                int status{};
                pid_t waited{};
                do { waited = ::waitpid(child, &status, 0); } while (waited < 0 && errno == EINTR);
                EXPECT_EQ(waited, child);
                EXPECT_TRUE(WIFEXITED(status) && WEXITSTATUS(status) == 0);
                EXPECT_TRUE(admitted);
                try {
                    sbk::edge::rauc_confirmation_lab::check_requester(pidfd.get(), install::Json{{"pid", child}});
                } catch (const std::runtime_error& error) {
                    EXPECT_STREQ(error.what(), "original updater exited");
                    throw;
                }
                break;
            }
            default: break;
            }
        });
        ++dispatches;
        nor_sector = health.sector;
    };
    EXPECT_THROW(check(), std::runtime_error);
    io->after_bank_read = {};
    if (fault == PreparedGrantFault::stop_at_readback || fault == PreparedGrantFault::expiry_at_readback) {
        EXPECT_TRUE(hit_readback);
    }
    EXPECT_EQ(dispatches, 0U);
    EXPECT_EQ(nor_sector, health.before_sector);
}

INSTANTIATE_TEST_SUITE_P(PreparedGrantBoundaries, RaucPreparedGrantDenied, ::testing::Values(PreparedGrantFault::missing,
    PreparedGrantFault::wrong_operation, PreparedGrantFault::different_intent, PreparedGrantFault::terminal,
    PreparedGrantFault::head_during_read, PreparedGrantFault::bank_during_read, PreparedGrantFault::head_at_cut,
    PreparedGrantFault::bank_at_cut, PreparedGrantFault::revoke, PreparedGrantFault::stop, PreparedGrantFault::expiry,
    PreparedGrantFault::requester_exit, PreparedGrantFault::reader, PreparedGrantFault::head_padding_at_cut,
    PreparedGrantFault::bank_padding_at_cut, PreparedGrantFault::bank_extent_at_cut, PreparedGrantFault::stop_at_readback,
    PreparedGrantFault::expiry_at_readback));

class RaucRollingSettlement : public RaucRollingForeground {
protected:
    sbk::edge::boot_effect_lab::RollingGrant grant;
    std::string sector;

    sbk::edge::update::UpdateWindow inspect_window() const {
        const auto now = owner_clock->now().value();
        return {*owner_clock, now, now.monotonic_ms + 1000, 5, cancelled.get_token()};
    }

    void prepare_settlement(const HealthFixture& health, bool planned = true) {
        start_foreground();
        const auto writes = publisher->scope_write(scope->operation());
        prepare_grant(health, planned);
        grant.latch_attempt();
        sector = health.sector;
        grant.record_quiescent_readback({health.operation, health.boot, "rauc-healthy-B",
            install::record::sha(health.before_sector), install::record::sha(sector)});
    }

    auto acquire(const sbk::edge::update::UpdateWindow& window, const HealthFixture& health) {
        return publisher->scope_settlement(window, grant.readback().value(), health.health_intent, [&](const auto& w) {
            if (!w.live() || install::record::sha(sector) != grant.readback()->after_sha256) {
                throw std::runtime_error("fixture whole-sector readback changed");
            }
        });
    }

    auto settle(const HealthFixture& health) {
        return plans().recover(health.operation, planned_observation(health, sector, health.boot), true);
    }

    bool confirmed(const HealthFixture& health) {
        const auto proof = history().latest_good();
        return proof && proof->value.operation == health.operation && plans().receipt(health.operation).has_value();
    }
};

TEST_F(RaucRollingSettlement, ExpiredConfirmAllowsOnlyExactProofInFreshInspectAndNeverDispatchesAgain) {
    const HealthFixture health(installed, Slot::b, 33, 5);
    const auto original = inspect_window();
    {
        start_foreground();
        const auto writes = publisher->scope_write(scope->operation());
        prepare_grant(health, true);
        grant.latch_attempt();
        sector = health.sector;
        owner_clock->offset += 1000;
        ASSERT_FALSE(original.live());
        sbk::edge::boot_effect_lab::complete_health_readback(&grant,
            {health.operation, health.boot, "rauc-healthy-B",
                install::record::sha(health.before_sector), install::record::sha(sector)},
            [] { ADD_FAILURE() << "rolling readback used the expired confirm writer"; });
        ASSERT_TRUE(grant.readback());
    }
    EXPECT_THROW(acquire(original, health), std::runtime_error);
    EXPECT_FALSE(confirmed(health));
    EXPECT_THROW(grant.latch_attempt(), std::runtime_error);
    const auto fresh = inspect_window();
    {
        const auto write = acquire(fresh, health);
        EXPECT_THROW(publisher->compact(fresh), std::runtime_error);
        EXPECT_THROW(publisher->publish("health-plan-" + health.operation + ".json", "foreign", {}, {}), std::runtime_error);
        EXPECT_THROW(publisher->publish("healthy-" + health.operation + "-receipt.json", "changed", {}, {}), std::runtime_error);
        EXPECT_EQ(settle(health).at("phase"), "confirmed");
        publisher->check_settled();
        EXPECT_TRUE(confirmed(health));
    }
    const auto before = file_test::get(storage_root.path / health_store::active);
    {
        const auto second = acquire(inspect_window(), health);
        EXPECT_EQ(settle(health).at("phase"), "confirmed");
        publisher->check_settled();
    }
    EXPECT_EQ(file_test::get(storage_root.path / health_store::active), before);
    EXPECT_EQ(sector, health.sector);
    EXPECT_THROW(grant.latch_attempt(), std::runtime_error);
}

TEST_F(RaucRollingSettlement, LostGrantAckWithoutObservedEffectLatchesDispatchAndCannotSettle) {
    sbk::edge::boot_effect_lab::RollingGrant uncertain;
    uncertain.latch_attempt();
    EXPECT_TRUE(uncertain.attempted());
    EXPECT_FALSE(uncertain.readback());
    EXPECT_THROW(uncertain.latch_attempt(), std::runtime_error);
}

TEST_F(RaucRollingSettlement, LegacyReadbackKeepsSynchronousReceiptPublication) {
    bool published = false;
    sbk::edge::boot_effect_lab::complete_health_readback(nullptr, {}, [&] { published = true; });
    EXPECT_TRUE(published);
}

TEST_F(RaucRollingSettlement, SeparateInspectsPublishOnlyMissingRecordAndReadTerminalWithoutResync) {
    const HealthFixture health(installed,Slot::b,33,5);
    prepare_settlement(health);
    const auto plan = plans().load(health.operation);
    ASSERT_TRUE(plan);
    const auto actual = planned_observation(health,sector,health.boot);
    const auto receipt = health_plan::expected_receipt(health.health_intent);
    const auto good = sbk::edge::rauc_last_good_record::encode(plan->expected);
    using sbk::edge::rauc_health_lab::publish_rolling_completion_record;
    unsigned files=0, directories=0;
    io->after_sync = [&](bool directory) { if (directory) { ++directories; } else { ++files; } };
    {
        const auto inspect = acquire(inspect_window(),health);
        EXPECT_THROW(publish_rolling_completion_record(plans(),history(),*plan,actual,receipt,receipt+' ',{}),std::runtime_error);
        EXPECT_FALSE(publish_rolling_completion_record(plans(),history(),*plan,actual,receipt,{},{}));
        EXPECT_TRUE(plans().receipt(health.operation));
        EXPECT_FALSE(confirmed(health));
        EXPECT_EQ(files,2U);
    }
    {
        const auto inspect = acquire(inspect_window(),health);
        EXPECT_TRUE(publish_rolling_completion_record(plans(),history(),*plan,actual,receipt,receipt,{}));
        EXPECT_TRUE(confirmed(health));
        EXPECT_EQ(files,4U);
    }
    const auto before = directories;
    {
        const auto inspect = acquire(inspect_window(),health);
        EXPECT_THROW(publish_rolling_completion_record(plans(),history(),*plan,actual,receipt,receipt,good+' '),std::runtime_error);
        EXPECT_TRUE(publish_rolling_completion_record(plans(),history(),*plan,actual,receipt,receipt,good));
        publisher->check_settled();
        EXPECT_EQ(files,4U);
        EXPECT_EQ(directories,before);
    }
    io->after_sync = {};
    EXPECT_EQ(sector,health.sector);
    EXPECT_THROW(grant.latch_attempt(),std::runtime_error);
}

TEST_F(RaucRollingSettlement, MissingPlanCannotOpenStorageScope) {
    const HealthFixture health(installed, Slot::b, 33, 5);
    prepare_settlement(health, false);
    EXPECT_THROW(acquire(inspect_window(), health), std::runtime_error);
    EXPECT_FALSE(confirmed(health));
    EXPECT_EQ(sector, health.sector);
}

enum class SettlementFault { wrong_boot, wrong_slot, tail, reset, reader, stop, expiry, revoke };
class RaucRollingSettlementDenied : public RaucRollingSettlement,
    public ::testing::WithParamInterface<SettlementFault> {};

TEST_P(RaucRollingSettlementDenied, ChangedContextBeforeReceiptCannotPublishTerminalProof) {
    const HealthFixture health(installed, Slot::b, 33, 5);
    prepare_settlement(health);
    const auto active = storage_root.path / health_store::active;
    const auto before = file_test::get(active);
    auto measurement = grant.readback().value();
    switch (GetParam()) {
    case SettlementFault::wrong_boot: measurement.boot = "1627282c-9ccf-4fb7-a733-a17a28c30f81"; break;
    case SettlementFault::wrong_slot: measurement.action = "rauc-healthy-A"; break;
    default: break;
    }
    const auto fresh = inspect_window();
    const auto reserve = [&] {
        const auto writes = publisher->scope_settlement(fresh, measurement, health.health_intent, [&](const auto& w) {
            if (!w.live() || install::record::sha(sector) != measurement.after_sha256) { throw std::runtime_error("fixture NOR changed"); }
        });
        unsigned synced = 0;
        io->after_sync = [&](bool directory) {
            if (directory || ++synced != 1) { return; }
            switch (GetParam()) {
            case SettlementFault::tail: sector.back() ^= 1; break;
            case SettlementFault::reset: mutate_reset(); break;
            case SettlementFault::reader: {
                const auto path = slot_b.path / sbk::edge::root_reader_source::metadata_path;
                file_test::put(path, file_test::get(path) + " ");
                break;
            }
            case SettlementFault::stop: cancelled.request_stop(); break;
            case SettlementFault::expiry: owner_clock->offset += 1000; break;
            case SettlementFault::revoke: record_owner->stop(); break;
            default: break;
            }
        };
        (void)settle(health);
    };
    EXPECT_THROW(reserve(), std::runtime_error);
    io->after_sync = {};
    EXPECT_EQ(file_test::get(active), before);
    EXPECT_THROW(grant.latch_attempt(), std::runtime_error);
}

INSTANTIATE_TEST_SUITE_P(ObservedEffectInputs, RaucRollingSettlementDenied, ::testing::Values(SettlementFault::wrong_boot,
    SettlementFault::wrong_slot, SettlementFault::tail, SettlementFault::reset, SettlementFault::reader,
    SettlementFault::stop, SettlementFault::expiry, SettlementFault::revoke));

enum class SettlementCut { before_receipt_exchange, after_receipt_exchange, after_last_good_exchange };
class RaucRollingSettlementReopen : public RaucRollingSettlement,
    public ::testing::WithParamInterface<SettlementCut> {};

TEST_P(RaucRollingSettlementReopen, InspectReopensAuthoritativeHeadAndCompletesOnlyTheMissingProof) {
    const HealthFixture health(installed, Slot::b, 33, 5);
    prepare_settlement(health);
    const auto cut = GetParam();
    const auto active = storage_root.path / health_store::active;
    const auto before = file_test::get(active);
    {
        const auto writes = acquire(inspect_window(), health);
        unsigned synced = 0;
        io->after_sync = [&](bool directory) {
            if (directory) { return; }
            ++synced;
            if (cut == SettlementCut::before_receipt_exchange && synced == 1) { sector.back() ^= 1; }
            if ((cut == SettlementCut::after_receipt_exchange && synced == 2) ||
                (cut == SettlementCut::after_last_good_exchange && synced == 4)) { io->fail_directory_sync = true; }
        };
        EXPECT_THROW(settle(health), std::runtime_error);
        io->after_sync = {};
    }
    EXPECT_EQ(file_test::get(active) == before, cut == SettlementCut::before_receipt_exchange);
    EXPECT_THROW(publisher->logical_records(), std::runtime_error);
    sector = health.sector;
    {
        const auto writes = acquire(inspect_window(), health);
        EXPECT_EQ(plans().receipt(health.operation).has_value(), cut != SettlementCut::before_receipt_exchange);
        EXPECT_EQ(confirmed(health), cut == SettlementCut::after_last_good_exchange);
        EXPECT_EQ(settle(health).at("phase"), "confirmed");
        publisher->check_settled();
        EXPECT_TRUE(confirmed(health));
    }
    EXPECT_THROW(grant.latch_attempt(), std::runtime_error);
}

INSTANTIATE_TEST_SUITE_P(OldOrNewHead, RaucRollingSettlementReopen, ::testing::Values(SettlementCut::before_receipt_exchange,
    SettlementCut::after_receipt_exchange, SettlementCut::after_last_good_exchange));

enum class ReopenFault { foreign_head, corrupt_bank, root, extent, expiry_in_sync, stop_in_sync };
class RaucRollingSettlementReopenDenied : public RaucRollingSettlement,
    public ::testing::WithParamInterface<ReopenFault> {};

TEST_P(RaucRollingSettlementReopenDenied, ReopenCannotAcceptForeignOrUnverifiedSelection) {
    const HealthFixture health(installed, Slot::b, 33, 5);
    prepare_settlement(health);
    {
        const auto writes = acquire(inspect_window(), health);
        unsigned synced = 0;
        io->after_sync = [&](bool directory) { if (!directory && ++synced == 2) { io->fail_directory_sync = true; } };
        EXPECT_THROW(settle(health), std::runtime_error);
        io->after_sync = {};
    }
    const auto root = storage_root.path;
    const auto active = root / health_store::active;
    const auto fault = GetParam();
    const auto observed_file = file_test::get(active);
    file_test::TempRoot relocated;
    const auto old_root = relocated.path / "moved-root";
    switch (fault) {
    case ReopenFault::foreign_head: {
        const auto frame = health_store::frame(health_window::Store::head_magic,
            health_store::encode_head({0,7,digest('7')}),health_store::small_bytes);
        std::fstream file(active,std::ios::in|std::ios::out|std::ios::binary);
        file.write(frame.data(),static_cast<std::streamsize>(frame.size()));
        file.close();
        ASSERT_TRUE(file);
        break;
    }
    case ReopenFault::corrupt_bank: corrupt(health_store::banks[0]); break;
    case ReopenFault::root: {
        std::filesystem::rename(root, old_root);
        std::filesystem::create_directory(root);
        break;
    }
    case ReopenFault::extent: std::filesystem::resize_file(root / health_store::banks[0], 1U); break;
    case ReopenFault::expiry_in_sync:
        io->after_sync = [&](bool directory) { if (directory) { owner_clock->offset += 1000; } };
        break;
    case ReopenFault::stop_in_sync:
        io->after_sync = [&](bool directory) { if (directory) { cancelled.request_stop(); } };
        break;
    }
    EXPECT_THROW(acquire(inspect_window(), health), std::exception);
    io->after_sync = {};
    EXPECT_THROW(publisher->logical_records(), std::runtime_error);
    if (fault != ReopenFault::foreign_head) {
        EXPECT_EQ(file_test::get(fault == ReopenFault::root ? old_root / health_store::active : active), observed_file);
    }
    EXPECT_THROW(grant.latch_attempt(), std::runtime_error);
}

INSTANTIATE_TEST_SUITE_P(RejectUnsafeReopen, RaucRollingSettlementReopenDenied, ::testing::Values(ReopenFault::foreign_head,
    ReopenFault::corrupt_bank, ReopenFault::root, ReopenFault::extent, ReopenFault::expiry_in_sync, ReopenFault::stop_in_sync));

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
        EXPECT_TRUE(before.proves_source_fallback(source));
        EXPECT_FALSE(before.proves_source_fallback(fixture.confirmed.running));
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
    EXPECT_TRUE(provisional.proves_source_fallback(fixture.recovered.running));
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
    EXPECT_FALSE(view.proves_source_fallback(candidate));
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
    EXPECT_TRUE(after.proves_source_fallback(GetParam()));
    const auto result=health_plans().recover(health.operation,planned_observation(health,health.sector,health.boot),true);
    EXPECT_EQ(result.at("phase"),"confirmed");
    const auto good=guarded_owner().latest_good(); ASSERT_TRUE(good);
    EXPECT_EQ(good->value.running,GetParam()); EXPECT_EQ(good->value.boot,health.boot);
    const auto resumed=capture(health.sector);
    EXPECT_FALSE(resumed.promotes_source());
    EXPECT_TRUE(resumed.proves_source_fallback(GetParam()));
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
TEST_F(RaucHealthPreinstall, NativePreinstallChecksTheNamedBankBeforeReturningAndBeforeEffects) {
    DispatchRoot state;
    const auto target=state.path/Bank::directory_name(1);
    const auto owner=guarded_owner();
    EXPECT_THROW(Bank::preallocate_named(owner,state.directory.get(),resources.directory.get(),resources.lease.get(),
        installed.installed,2),std::runtime_error);
    EXPECT_FALSE(std::filesystem::exists(resources.path/"preallocation.json"));

    std::filesystem::rename(resources.path,target);
    resources.path=target;
    bank=Bank::preallocate_named(owner,state.directory.get(),resources.directory.get(),resources.lease.get(),installed.installed,2);
    bank->check_pending();
    const auto moved=state.path/"renamed";
    std::filesystem::rename(target,moved);
    resources.path=moved;
    ASSERT_TRUE(std::filesystem::create_directory(target));
    EXPECT_THROW(bank->check_pending(),std::runtime_error);
    EXPECT_FALSE(owner.snapshot().latest_disarm);
    EXPECT_TRUE(std::filesystem::exists(moved/"preallocation.json"));
    EXPECT_FALSE(std::filesystem::exists(target/"preallocation.json"));
}
TEST_F(RaucHealthPreinstall, ExtraAllocationPastTheReservedRangeCannotSatisfyPendingCapacity) {
    reserve();
    const auto path=resources.path/"s0-receipt.reserve";
    const auto bytes=static_cast<off_t>(install::max_record_bytes);
    const journal::Fd file(::open(path.c_str(),O_RDWR|O_NOFOLLOW|O_CLOEXEC));
    ASSERT_GE(file.get(),0);
    ASSERT_EQ(::ftruncate(file.get(),1),0);
    ASSERT_EQ(::ftruncate(file.get(),0),0);
    ASSERT_EQ(DispatchRoot::info(path).st_blocks,0);
    ASSERT_EQ(::fallocate(file.get(),FALLOC_FL_KEEP_SIZE,bytes*2,bytes),0);
    const auto after=DispatchRoot::info(path);
    ASSERT_EQ(after.st_size,0);
    ASSERT_GE(after.st_blocks*512,bytes);
    EXPECT_THROW(bank->check_pending(),std::runtime_error);
    EXPECT_EQ(DispatchRoot::info(path).st_blocks,after.st_blocks);
    EXPECT_FALSE(guarded_owner().snapshot().latest_disarm);
}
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
    EXPECT_NO_THROW(owner.check_pending_activation_dispatch(*reopened));
    auto stamp=fixture.intent.before;stamp.sector_sha256=digest('d');--stamp.source_attempts;
    EXPECT_EQ(owner.complete_activation(1,"15000000-0000-0000-0000-000000000000",fixture.intent.source,stamp,true,true,reopened.get()).outcome,activation::Readback::unchanged);
    EXPECT_TRUE(reopened->consumed());EXPECT_EQ(reopened->capacity_bytes(),0U);
    EXPECT_THROW(owner.check_pending_activation_dispatch(*reopened),std::runtime_error);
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
    std::shared_ptr<file_test::FaultControl> record_faults;
    std::unique_ptr<sbk::edge::update::RootJobRecordStore> store;
    std::shared_ptr<sbk::edge::update::RootJobRecordSession> session;
    std::shared_ptr<mapped::Publisher> publisher;
    sbk::edge::update::RootJobRecordRequest request;
    mapped::Publisher::Profile profile=mapped::Publisher::Profile::immutable_records;
    std::unique_ptr<sbk::edge::platform::DurableFiles> wrap_files(std::unique_ptr<sbk::edge::platform::DurableFiles> files){
        if(record_faults){return std::make_unique<file_test::FaultFiles>(std::move(files),record_faults);}
        return files;
    }
    void fill_admissions(std::size_t entries_with_owner_lock){
        namespace update=sbk::edge::update;
        namespace channel=update::development;
        for(std::size_t entry=1;entry<entries_with_owner_lock;++entry){
            const update::Identity boot{0x81,static_cast<unsigned char>(entry)};
            const update::TrialBinding binding{{1},boot,{3},{4},{5},{6},1,"B"};
            const update::BackendObservation observed{binding,{}, {500,501},boot,{},500,3,update::BackendPhase::trial,true,false};
            const auto admission=channel::encode_confirmation_response({{9},1,channel::ConfirmationMethod::inspect,observed,{}});
            put("health-admission-"+slots::hs(boot)+".json",install::Json{{"format","sbk.edge.native-health-admission"},
                {"version",1},{"native_sha256",digest('a')},{"admission",admission}}.dump());
        }
    }
    void make(std::size_t count=32,bool initialize=true,mapped::Publisher::Profile selected=mapped::Publisher::Profile::immutable_records){
        using namespace sbk::edge;
        profile=selected;
        auto files=platform::linux::open_durable_files(record_root.path,record_io);ASSERT_TRUE(files.ok());
        store=std::make_unique<update::RootJobRecordStore>(wrap_files(std::move(files.files)));
        request=mapped::Publisher::request({std::string(32,'2'),fixture.installed.job,fixture.installed.job,"A","B",
            fixture.installed.release_sha256,std::string(32,'4'),1,2},count,profile);
        const auto opened=store->create(request);ASSERT_TRUE(opened.ok());session=opened.session;
        publisher=std::make_shared<mapped::Publisher>(session,directory.get(),lease.get(),fixture.installed,initialize,::geteuid(),::getegid(),profile);
    }
    journal::Journal mapped_owner(){return {directory.get(),lease.get(),journal::DisarmPolicy::required,::geteuid(),::getegid(),{},journal::FallbackPolicy::supported,publisher};}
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
        return mapped_owner().record_good(fixture.installed.generation,health.boot,health.running,health.operation,health.nor);
    }
    void restart(bool from_installed_intent=false){
        publisher.reset();store.reset();auto files=sbk::edge::platform::linux::open_durable_files(record_root.path);ASSERT_TRUE(files.ok());
        store=std::make_unique<sbk::edge::update::RootJobRecordStore>(wrap_files(std::move(files.files)));
        using Space=sbk::edge::update::RootJobRecordSpace;
        const auto space=profile==mapped::Publisher::Profile::fixed_health?Space::reserved_only:Space::preserve_floor;
        auto opened=store->open(request,{},space);ASSERT_TRUE(opened.ok());session=opened.session;
        if(from_installed_intent){
            publisher=mapped::Publisher::open_installed(session,directory.get(),lease.get(),{},::geteuid(),::getegid());
        }else{
            publisher=std::make_shared<mapped::Publisher>(session,directory.get(),lease.get(),fixture.installed,false,::geteuid(),::getegid(),profile);
        }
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
TEST_F(RaucMappedJournal, DifferentLogicalJobCannotClaimMatchingInstallationSlots) {
    using namespace sbk::edge;
    auto files=platform::linux::open_durable_files(record_root.path,record_io);
    ASSERT_TRUE(files.ok());
    store=std::make_unique<update::RootJobRecordStore>(std::move(files.files));
    const std::string other_job(32,'3');
    ASSERT_NE(other_job,fixture.installed.job);
    request=mapped::Publisher::request({std::string(32,'2'),other_job,fixture.installed.job,"A","B",
        fixture.installed.release_sha256,std::string(32,'4'),1,2});
    const auto opened=store->create(request);
    ASSERT_TRUE(opened.ok());
    EXPECT_THROW((mapped::Publisher{opened.session,directory.get(),lease.get(),fixture.installed,true,::geteuid(),::getegid()}),std::runtime_error);
    const auto binding=opened.session->read("journal-binding");
    ASSERT_TRUE(binding.ok());
    EXPECT_EQ(binding.state,update::RootJobRecordState::unused_bytes);
}
TEST_F(RaucMappedJournal, ExistingNativeFilesRemainReadableWithMappedHealth){
    publish_installed(fixture);make();EXPECT_TRUE(mapped_owner().latest()->receipt);
    EXPECT_EQ(mapped_owner().prepare_activation(fixture.intent,fixture.intent.before),journal::Begin::published);
    EXPECT_EQ(publisher->logical_records().size(),1U);EXPECT_TRUE(std::filesystem::exists(root/"install-1-intent.json"));
    restart();EXPECT_TRUE(mapped_owner().latest_activation());
}
TEST_F(RaucMappedJournal, PoolShortOfFallbackBudgetCannotReserveHealthBankBeforeDisarm) {
    make(13);
    using Bank=health_capacity::Bank;
    DispatchRoot resources;
    EXPECT_THROW(Bank::preallocate(mapped_owner(),resources.directory.get(),resources.lease.get(),fixture.installed,1),std::runtime_error);
    EXPECT_FALSE(std::filesystem::exists(resources.path/"preallocation.json"));
    EXPECT_EQ(std::distance(std::filesystem::directory_iterator(resources.path),std::filesystem::directory_iterator{}),1);
    EXPECT_FALSE(mapped_owner().snapshot().latest_disarm);
}
TEST_F(RaucMappedJournal, PolicyWithoutFallbackCanReserveBankWithInstallSlotsOnly) {
    make(6);
    const journal::Journal owner(directory.get(),lease.get(),journal::DisarmPolicy::required,::geteuid(),::getegid(),
        {},journal::FallbackPolicy::reject,publisher);
    using Bank=health_capacity::Bank;
    DispatchRoot resources;
    auto bank=Bank::preallocate(owner,resources.directory.get(),resources.lease.get(),fixture.installed,1);
    EXPECT_NO_THROW(bank->check_pending());
    EXPECT_FALSE(owner.snapshot().latest_disarm);
}
TEST_F(RaucMappedJournal, FallbackEntryQuotaRejectsBankBeforeDisarmDespiteEnoughPhysicalSlots) {
    fill_admissions(111);
    make(14);
    using Bank=health_capacity::Bank;
    DispatchRoot resources;
    const auto owner=mapped_owner();
    ASSERT_EQ(owner.snapshot().entries,111U);
    EXPECT_THROW(Bank::preallocate(owner,resources.directory.get(),resources.lease.get(),fixture.installed,1),std::runtime_error);
    EXPECT_EQ(std::distance(std::filesystem::directory_iterator(resources.path),std::filesystem::directory_iterator{}),1);
    EXPECT_FALSE(owner.snapshot().latest_disarm);
}
TEST_F(RaucMappedJournal, FallbackEntryQuotaCountsDurableInstallRecordsOnceAtExactLimit) {
    fill_admissions(110);
    make(14);
    using Bank=health_capacity::Bank;
    DispatchRoot resources;
    const auto owner=mapped_owner();
    ASSERT_EQ(owner.snapshot().entries,110U);
    auto bank=Bank::preallocate(owner,resources.directory.get(),resources.lease.get(),fixture.installed,1);
    ASSERT_TRUE(bank);
    installed();
    EXPECT_EQ(owner.snapshot().entries,114U);
    EXPECT_NO_THROW(bank->check_pending());
    EXPECT_NO_THROW(bank->seal_installed());
}
TEST_F(RaucMappedJournal, ForeignHealthScopeCannotUseTheSameGenerationPool) {
    make();
    using Bank=health_capacity::Bank;
    DispatchRoot resources;
    auto other=fixture.installed;
    other.candidate_sha256=digest('f');
    ASSERT_NE(other.candidate_sha256,fixture.installed.candidate_sha256);
    ASSERT_TRUE(install::valid(other));
    EXPECT_THROW(Bank::preallocate(mapped_owner(),resources.directory.get(),resources.lease.get(),other,1),std::runtime_error);
    EXPECT_EQ(std::distance(std::filesystem::directory_iterator(resources.path),std::filesystem::directory_iterator{}),1);
    EXPECT_FALSE(mapped_owner().snapshot().latest_disarm);
}
TEST_F(RaucMappedJournal, PendingHealthBankDetectsLostJournalExtentBeforeDisarm) {
    make(13,true,mapped::Publisher::Profile::dispatch_v2);
    using Bank=health_capacity::Bank;
    DispatchRoot resources;
    auto bank=Bank::preallocate(mapped_owner(),resources.directory.get(),resources.lease.get(),fixture.installed,1);
    ASSERT_NO_THROW(bank->check_pending());
    const auto& record=session->inventory().records.back();
    const auto path=record_root.path/("job-"+request.scope.reservation_id)/record.path;
    const journal::Fd file(::open(path.c_str(),O_WRONLY|O_NOFOLLOW|O_CLOEXEC));
    ASSERT_GE(file.get(),0);
    ASSERT_EQ(::fallocate(file.get(),FALLOC_FL_PUNCH_HOLE|FALLOC_FL_KEEP_SIZE,0,static_cast<off_t>(record.capacity_bytes)),0);
    EXPECT_THROW(bank->check_pending(),std::runtime_error);
    EXPECT_FALSE(session->valid());
    EXPECT_TRUE(std::filesystem::exists(resources.path/"preallocation.json"));
}
TEST_F(RaucMappedJournal, PreinstalledBankPublishesThroughMappedOwnerUsingReservedInodes) {
    make(14);
    using Bank=health_capacity::Bank;
    DispatchRoot state,resources;
    const auto target=state.path/Bank::directory_name(1);
    std::filesystem::rename(resources.path,target);
    resources.path=target;
    {
        const journal::Journal borrowed(directory.get(),lease.get(),journal::DisarmPolicy::required,::geteuid(),::getegid(),
            {},journal::FallbackPolicy::supported,publisher.get());
        EXPECT_THROW(Bank::preallocate_named(borrowed,state.directory.get(),resources.directory.get(),resources.lease.get(),
            fixture.installed,2),std::runtime_error);
        EXPECT_FALSE(std::filesystem::exists(target/"preallocation.json"));
    }
    auto bank=Bank::preallocate_named(mapped_owner(),state.directory.get(),resources.directory.get(),resources.lease.get(),fixture.installed,2);
    const auto receipt_inode=bank->inode(0,Bank::Role::receipt);
    installed();
    EXPECT_NO_THROW(bank->check_pending());
    bank->seal_installed();
    bank.reset();
    resources.lease.reset();
    restart();
    bank=Bank::open_preinstalled(mapped_owner(),state.directory.get(),1);
    EXPECT_EQ(bank->inode(0,Bank::Role::receipt),receipt_inode);
    EXPECT_FALSE(std::filesystem::exists(root/"install-1-receipt.json"));

    {
        const auto owner=mapped_owner();
        ASSERT_EQ(owner.prepare_activation(fixture.intent,fixture.intent.before),journal::Begin::published);
        (void)owner.complete_activation(1,fixture.intent.boot,fixture.installed.source,fixture.intent.after,true,false);
    }
    const HealthFixture health{fixture,Slot::b,2,5};
    {
        auto health_session=bank->bind(install::Json::parse(health.health_intent));
        plan_store::Journal plans(directory.get(),lease.get(),::geteuid(),::getegid(),{},journal::FallbackPolicy::supported,health_session.get());
        ASSERT_EQ(plans.publish_intent(install::Json::parse(health.health_intent)),journal::Begin::published);
        ASSERT_EQ(plans.prepare(planned_health(health)),journal::Begin::published);
        EXPECT_EQ(plans.recover(health.operation,planned_observation(health,health.sector,health.boot),true).at("phase"),"confirmed");
    }
    const auto receipt=root/("healthy-"+health.operation+"-receipt.json");
    EXPECT_EQ(static_cast<std::uint64_t>(DispatchRoot::info(receipt).st_ino),receipt_inode);
    EXPECT_FALSE(std::filesystem::exists(root/("healthy-"+health.operation+"-receipt.next")));
    EXPECT_TRUE(mapped_owner().latest_good());
    bank.reset();restart();
    bank=Bank::open_preinstalled(mapped_owner(),state.directory.get(),1);
    EXPECT_EQ(bank->inode(0,Bank::Role::receipt),receipt_inode);
    EXPECT_TRUE(mapped_owner().latest_good());
    const std::weak_ptr<mapped::Publisher> retained=publisher;
    publisher.reset();
    EXPECT_FALSE(retained.expired());
    EXPECT_NO_THROW(bank->revalidate_resources());
    store->stop();
    EXPECT_THROW(bank->revalidate_resources(),std::runtime_error);
    bank.reset();
    EXPECT_TRUE(retained.expired());
}
class RaucMappedHealthWriter:public RaucMappedJournal {
protected:
    using Bank=health_capacity::Bank;
    void SetUp() override {
        RaucInstallJournal::SetUp();
        if(HasFatalFailure()){return;}
        make(14);
        if(HasFatalFailure()){return;}
        const auto target=state.path/Bank::directory_name(1);
        std::filesystem::rename(resources.path,target);
        resources.path=target;
        bank=Bank::preallocate_named(mapped_owner(),state.directory.get(),resources.directory.get(),resources.lease.get(),fixture.installed,2);
        installed();
        if(HasFatalFailure()){return;}
        bank->seal_installed();
        const auto owner=mapped_owner();
        ASSERT_EQ(owner.prepare_activation(fixture.intent,fixture.intent.before),journal::Begin::published);
        (void)owner.complete_activation(1,fixture.intent.boot,fixture.installed.source,fixture.intent.after,true,false);
    }
    auto plans(Bank::Session& session,journal::Journal::Cut cut={}) {
        return plan_store::Journal(directory.get(),lease.get(),::geteuid(),::getegid(),std::move(cut),journal::FallbackPolicy::supported,&session);
    }
    DispatchRoot state,resources;
    HealthFixture health{fixture,Slot::b,2,5};
    std::unique_ptr<Bank> bank;
};
TEST_F(RaucMappedHealthWriter, MinimumFallbackPoolPreservesSourceHealthOnReservedInodes) {
    FallbackFixture scenario;
    scenario.confirmed.health_receipt=health_plan::expected_receipt(scenario.confirmed.health_intent);
    scenario.previous_good=good::encode(good::make(scenario.confirmed.evidence(),scenario.confirmed.running,scenario.confirmed.nor,1,""));
    const auto confirm_health=[&](const HealthFixture& attempt){
        const auto intent=install::Json::parse(attempt.health_intent);
        auto health_session=bank->bind(intent);
        auto owner=plans(*health_session);
        EXPECT_EQ(owner.publish_intent(intent),journal::Begin::published);
        EXPECT_EQ(owner.prepare_native(intent,nor::health_preimage_stamp(attempt.before_sector,{attempt.running}),
            attempt.nor,attempt.running),journal::Begin::published);
        return owner.recover(attempt.operation,planned_observation(attempt,attempt.sector,attempt.boot),true).at("phase");
    };
    ASSERT_EQ(confirm_health(scenario.confirmed),"confirmed");
    ASSERT_TRUE(mapped_owner().latest_good());
    EXPECT_EQ(mapped_owner().latest_good()->bytes,scenario.previous_good);
    const auto observation=scenario.observation();
    ASSERT_TRUE(observation);
    fallback_store::Journal observations(directory.get(),lease.get(),::geteuid(),::getegid(),{},publisher.get());
    EXPECT_EQ(observations.publish(*observation),journal::Begin::published);
    EXPECT_TRUE(mapped_owner().snapshot().fallback_pending);
    const auto receipt_inode=bank->inode(1,Bank::Role::receipt);
    EXPECT_EQ(confirm_health(scenario.recovered),"confirmed");
    ASSERT_TRUE(mapped_owner().latest_good());
    EXPECT_EQ(mapped_owner().latest_good()->value.revision,2U);
    EXPECT_FALSE(mapped_owner().snapshot().fallback_pending);
    const auto receipt=root/("healthy-"+scenario.recovered.operation+"-receipt.json");
    EXPECT_EQ(static_cast<std::uint64_t>(DispatchRoot::info(receipt).st_ino),receipt_inode);
}
TEST_F(RaucMappedHealthWriter, MoveInterruptedBeforeDirectorySyncRequiresReopenOnTheSameInode) {
    const auto intent=install::Json::parse(health.health_intent);
    const auto inode=bank->inode(0,Bank::Role::intent);
    const auto target=root/("healthy-"+health.operation+"-intent.json");
    {
        auto health_session=bank->bind(intent);
        auto interrupted=plans(*health_session,[](auto step){if(step==journal::PublishStep::renamed){throw std::runtime_error("health placement cut");}});
        EXPECT_THROW(interrupted.publish_intent(intent),std::runtime_error);
        EXPECT_THROW(mapped_owner().snapshot(),std::runtime_error);
    }
    ASSERT_EQ(static_cast<std::uint64_t>(DispatchRoot::info(target).st_ino),inode);
    bank.reset();resources.lease.reset();restart();
    bank=Bank::open_preinstalled(mapped_owner(),state.directory.get(),1);
    auto resumed=bank->find(health.operation);
    EXPECT_EQ(plans(*resumed).publish_intent(intent),journal::Begin::already_recorded);
    EXPECT_EQ(static_cast<std::uint64_t>(DispatchRoot::info(target).st_ino),inode);
    EXPECT_FALSE(std::filesystem::exists(root/("healthy-"+health.operation+"-intent.next")));
}
TEST_F(RaucMappedHealthWriter, MoveDoesNotAdoptAnUnexpectedJournalEntry) {
    const auto intent=install::Json::parse(health.health_intent);
    auto health_session=bank->bind(intent);
    auto changed=plans(*health_session,[&](auto step){if(step==journal::PublishStep::renamed){put("foreign.json","{}");}});
    try {
        changed.publish_intent(intent);
        FAIL()<<"unexpected journal entry was accepted";
    } catch(const std::runtime_error& error) {
        EXPECT_STREQ(error.what(),"mapped health placement changed other journal state");
    }
    EXPECT_THROW(mapped_owner().snapshot(),std::runtime_error);
    EXPECT_TRUE(std::filesystem::exists(root/"foreign.json"));
    EXPECT_EQ(static_cast<std::uint64_t>(DispatchRoot::info(root/("healthy-"+health.operation+"-intent.json")).st_ino),
        bank->inode(0,Bank::Role::intent));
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
    void begin(std::size_t count=32,mapped::Publisher::Profile selected=mapped::Publisher::Profile::dispatch_v2){
        make(count,true,selected);installed();fixture.intent.version=2;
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
class RaucFixedHealthSlots:public RaucMappedDispatch {
protected:
    void activate_fixed(){
        begin(13,mapped::Publisher::Profile::fixed_health);
        auto capacity=mapped_owner().open_mapped_dispatch(1);
        ASSERT_EQ(mapped_owner().prepare_activation_dispatch(1,capacity.get()),journal::Begin::published);
        ASSERT_EQ(complete(*capacity).outcome,activation::Readback::activated);
    }
    static std::pair<std::string,std::string> admission(const HealthFixture& health){
        auto boot=health.boot;
        std::erase(boot,'-');
        const auto context=install::Json::parse(health.health_intent).at("context");
        return {"health-admission-"+boot+".json",install::Json{{"format","sbk.edge.native-health-admission"},
            {"version",1},{"native_sha256",context.at("native_admission_sha256")},{"admission",context.at("admission")}}.dump()};
    }
    bool admit(const HealthFixture& health){
        const auto [name,bytes]=admission(health);
        return publisher->publish(name,bytes,{},{});
    }
};

class RaucConfigReservation : public ::testing::Test {
protected:
    using BootPolicy=sbk::edge::platform::linux::NorBootPolicy;
    file_test::TempRoot context,selection,metadata_jobs,record_jobs;
    std::shared_ptr<file_test::FaultControl> faults=std::make_shared<file_test::FaultControl>();
    sbk::edge::rauc_config_branch_writer::JobStorage job;
    const BootPolicy nor_policy{"nor",0,0,0,0,0,{{"slot-a","A","root-a"},{"slot-b","B","root-b"}}};
    const sbk::edge::storage::ConfigVersion active{file_test::identifier(1),"local",file_test::identifier(2),7,file_test::identifier(3)};
    const sbk::edge::storage::ConfigBranchForkPlan plan{file_test::identifier(4),file_test::identifier(5),"manager.config",
        "single-root-to-branches-v1",digest('a'),file_test::identifier(6),active,digest('b'),2,{},
        file_test::identifier(7),file_test::identifier(8),file_test::identifier(9),
        {{active.binding_id,active.revision,active.generation_id,file_test::identifier(10),digest('c'),digest('d')}}};
    std::string context_bytes,selection_bytes;

    void SetUp() override {
        using namespace sbk::edge::storage;
        const auto epoch=file_test::identifier(11);
        const ConfigBranchSlotSelection a{"slot-a",digest('e'),0,{},{},plan.source_branch_id,epoch,1,active,{}};
        const ConfigBranchSlotSelection b{"slot-b",digest('f'),0,{},{},file_test::identifier(12),epoch,1,
            {file_test::identifier(13),"local",file_test::identifier(14),1,file_test::identifier(15)}, {}};
        const auto c=encode_config_install_context({file_test::identifier(16),1,{{a.slot,a.release_sha256,0,{},{}},{b.slot,b.release_sha256,0,{},{}}}});
        const auto s=encode_config_branch_selections({file_test::identifier(17),file_test::identifier(18),1,{a,b}});
        ASSERT_TRUE(c&&s);
        context_bytes=*c;selection_bytes=*s;
        file_test::put(context.path/"install-context.json",context_bytes);
        file_test::put(selection.path/"selection.json",selection_bytes);
        faults->forward_record_operations=true;
        reopen();
    }
    void reopen(){
        using namespace sbk::edge;
        job={};
        job.publisher=std::make_unique<update::RootConfigPublisher>(file_test::files(context.path),
            file_test::files(selection.path),file_test::files(metadata_jobs.path));
        job.records=std::make_unique<update::RootJobRecordStore>(std::make_unique<file_test::FaultFiles>(
            file_test::files(record_jobs.path),faults));
        job.metadata_id=file_test::identifier(19);
        job.record_id=file_test::identifier(20);
        job.generic_count=13;
    }
    sbk::edge::update::RootConfigPublicationRequest request(){
        using namespace sbk::edge;
        return rauc_config_reservation::publication_request(job.publisher->inspect({},update::RootMetadataRead::read_only),
            plan,"slot-a","slot-b",1);
    }
    void anchors_unchanged() const {
        EXPECT_EQ(file_test::get(context.path/"install-context.json"),context_bytes);
        EXPECT_EQ(file_test::get(selection.path/"selection.json"),selection_bytes);
    }
};

TEST_F(RaucConfigReservation, ReleaseMatchesLogicalSlotIdsThroughPolicyBootnamesForTargetAndFallback){
    using namespace sbk::edge;
    namespace writer=rauc_config_branch_writer;
    auto metadata=request();
    const auto& target=metadata.target;
    update::RootJobRecordScope records{file_test::identifier(21),*target.job_id,*target.install_operation_id,
        "A","B",target.release_sha256,target.reset_epoch,target.install_generation,target.reset_generation};
    platform::linux::LinuxBootFacts boot;
    boot.current_slot="slot-b";boot.current_bootname="B";
    const auto matches=[&](auto role){return writer::release_metadata_slots_match(nor_policy,metadata,records,boot,role);};
    EXPECT_TRUE(matches(writer::ReleaseBoot::target));
    EXPECT_FALSE(matches(writer::ReleaseBoot::fallback));
    boot.current_slot="slot-a";boot.current_bootname="A";
    EXPECT_TRUE(matches(writer::ReleaseBoot::fallback));
    EXPECT_FALSE(matches(writer::ReleaseBoot::target));
    boot.current_bootname="B";
    EXPECT_FALSE(matches(writer::ReleaseBoot::fallback));
    boot.current_bootname="A";
    records.source_slot="slot-a";
    EXPECT_FALSE(matches(writer::ReleaseBoot::fallback));
    records.source_slot="A";
    metadata.source_slot="A";
    EXPECT_FALSE(matches(writer::ReleaseBoot::fallback));
    metadata.source_slot=metadata.target.slot;
    EXPECT_FALSE(matches(writer::ReleaseBoot::fallback));
}
TEST_F(RaucConfigReservation, ExactRetryCompletesMetadataOnlyReservationAndReusesBothOriginalInodeSets){
    using namespace sbk::edge;
    const auto proposed=request();
    const auto reserve=[&]{return rauc_config_reservation::reserve_pair(job,nor_policy,proposed,1);};
    const auto metadata_stage=context.path/("install-"+job.metadata_id+".tmp");
    const auto record_path=record_jobs.path/("job-"+job.record_id);
    job.generic_count=12;
    EXPECT_THROW(reserve(),std::runtime_error);
    EXPECT_FALSE(std::filesystem::exists(metadata_stage));
    job.generic_count=13;

    faults->fault=[](auto call,auto,bool after)->std::optional<platform::FileError>{
        if(call=="open_new_root"&&!after){return platform::FileError::no_space;}
        return {};
    };
    EXPECT_THROW(reserve(),std::runtime_error);
    ASSERT_TRUE(std::filesystem::exists(metadata_stage));
    EXPECT_FALSE(std::filesystem::exists(record_path));
    const auto metadata_inode=DispatchRoot::info(metadata_stage).st_ino;
    anchors_unchanged();

    faults->fault={};
    reopen();
    EXPECT_EQ(request(),proposed);
    platform::RecordReservationInventory record_inventory;
    {
        const auto [metadata,records]=reserve();
        ASSERT_TRUE(metadata->valid()&&records->valid());
        EXPECT_FALSE(metadata->metadata_complete());
        record_inventory=records->inventory();
    }
    reopen();
    const auto [metadata,records]=reserve();
    EXPECT_EQ(DispatchRoot::info(metadata_stage).st_ino,metadata_inode);
    EXPECT_EQ(records->inventory(),record_inventory);
    anchors_unchanged();
}

TEST_F(RaucConfigReservation, PartialRecordDirectoryIsPreservedAndCannotSignalReadiness){
    using namespace sbk::edge;
    const auto proposed=request();
    const auto record_path=record_jobs.path/("job-"+job.record_id);
    faults->fault=[](auto call,auto,bool after)->std::optional<platform::FileError>{
        if(call=="reserve_records"&&!after){return platform::FileError::no_space;}
        return {};
    };
    EXPECT_THROW(rauc_config_reservation::reserve_pair(job,nor_policy,proposed,1),std::runtime_error);
    ASSERT_TRUE(std::filesystem::is_directory(record_path));
    const auto record_inode=DispatchRoot::info(record_path).st_ino;
    EXPECT_FALSE(std::filesystem::exists(record_path/"manifest.json"));
    faults->fault={};
    reopen();
    EXPECT_THROW(rauc_config_reservation::reserve_pair(job,nor_policy,proposed,1),std::runtime_error);
    EXPECT_EQ(DispatchRoot::info(record_path).st_ino,record_inode);
    EXPECT_FALSE(std::filesystem::exists(record_path/"manifest.json"));
    anchors_unchanged();
}

TEST_F(RaucConfigReservation, FullRecordQuotaStopsBeforeChargingNewMetadata){
    using namespace sbk::edge;
    const auto proposed=request();
    auto record_request=rauc_config_branch_writer::fixed_health_request(job,nor_policy,proposed);
    for(unsigned i=0;i<4;++i){
        record_request.scope.reservation_id=file_test::identifier(40+i);
        ASSERT_TRUE(job.records->create(record_request).ok());
    }
    EXPECT_THROW(rauc_config_reservation::reserve_pair(job,nor_policy,proposed,1),std::runtime_error);
    const auto ledgers=job.publisher->inspect_jobs();
    ASSERT_EQ(ledgers.outcome,storage::StoreOutcome::loaded);
    EXPECT_TRUE(ledgers.jobs.empty());
    EXPECT_FALSE(std::filesystem::exists(context.path/("install-"+job.metadata_id+".tmp")));
    anchors_unchanged();
}

TEST_F(RaucConfigReservation, ExistingRecordRequiresTheExactSpecBeforeChargingMetadata){
    using namespace sbk::edge;
    const auto proposed=request();
    ++job.generic_count;
    ASSERT_TRUE(job.records->create(rauc_config_branch_writer::fixed_health_request(job,nor_policy,proposed)).ok());
    --job.generic_count;
    EXPECT_THROW(rauc_config_reservation::reserve_pair(job,nor_policy,proposed,1),std::runtime_error);
    EXPECT_TRUE(job.publisher->inspect_jobs().jobs.empty());
    anchors_unchanged();
}

TEST_F(RaucConfigReservation, InventoryBindsBothLedgersAndLeavesUnfinishedResourcesCharged){
    using namespace sbk::edge;
    namespace retention=rauc_config_retention;
    const auto proposed=request();
    {
        const auto [metadata,record]=rauc_config_reservation::reserve_pair(job,nor_policy,proposed,1);
        ASSERT_TRUE(metadata&&record);
    }
    const auto reserved=job.publisher->inspect_jobs();
    ASSERT_EQ(reserved.jobs.size(),1U);
    EXPECT_EQ(reserved.jobs.front().observed_phase,update::RootConfigJobPhase::reserved);
    ASSERT_EQ(job.publisher->publish(proposed).outcome,storage::StoreOutcome::saved);
    const auto partial_id=file_test::identifier(66);
    const auto partial=metadata_jobs.path/("reservation-"+partial_id+".next");
    ASSERT_TRUE(std::filesystem::create_directory(partial));
    ASSERT_EQ(::chmod(partial.c_str(),0700),0);
    const auto ledgers=job.publisher->inspect_jobs();
    ASSERT_EQ(ledgers.outcome,storage::StoreOutcome::loaded);
    ASSERT_EQ(ledgers.jobs.size(),2U);
    const auto unknown=std::ranges::find(ledgers.jobs,partial_id,&update::RootConfigJobInventoryRow::reservation_id);
    ASSERT_NE(unknown,ledgers.jobs.end());EXPECT_TRUE(unknown->pending);EXPECT_FALSE(unknown->request);
    EXPECT_FALSE(unknown->retention_binding);
    const auto metadata=job.publisher->inspect({},update::RootMetadataRead::read_only);
    const auto records=job.records->inspect_inventory();
    auto measured=std::array{retention::MeasuredSlot{"slot-a",digest('e')},retention::MeasuredSlot{"slot-b",plan.target_release_sha256}};
    const auto report=retention::summarize(metadata,nor_policy,ledgers,records,measured,{},job.generic_count);
    ASSERT_EQ(report.at("record_jobs").size(),1U);
    const auto& record=report.at("record_jobs").front();
    EXPECT_EQ(record.at("boot_slot"),"slot-b");
    EXPECT_EQ(record.at("metadata_reservation_id"),job.metadata_id);
    EXPECT_FALSE(record.at("journal_lineage").get<bool>());
    EXPECT_THROW(retention::reservation_retention_bindings(records,ledgers,report.at("record_jobs"),1),std::runtime_error);
    EXPECT_EQ(report.at("new_reservation_blockers"),(install::Json::array({"reservation_recovery","journal_recovery"})));
    EXPECT_FALSE(report.at("reclamation_authority").get<bool>());
    measured[1].release_sha256=digest('9');
    const auto mismatch=retention::summarize(metadata,nor_policy,ledgers,records,measured,{},job.generic_count);
    EXPECT_TRUE(mismatch.at("record_jobs").front().at("boot_slot").is_null());
    EXPECT_EQ(mismatch.at("new_reservation_blockers").front(),"slot_lineage");
    EXPECT_TRUE(std::filesystem::is_directory(partial));
}

TEST_F(RaucConfigReservation, ManagerRegistryInventoryPinsHoldAndResetToTheMeasuredSlot){
    using namespace sbk::edge;
    namespace retention=rauc_config_retention;
    namespace registry=rauc_config_registry_retention;
    const auto proposed=request();
    {
        const auto [metadata_job,record_job]=rauc_config_reservation::reserve_pair(job,nor_policy,proposed,1);
        ASSERT_TRUE(metadata_job&&record_job);
    }
    const auto metadata=job.publisher->inspect({},update::RootMetadataRead::read_only);
    const auto ledgers=job.publisher->inspect_jobs();
    const auto records=job.records->inspect_inventory();
    const std::array measured{retention::MeasuredSlot{"slot-a",digest('e')},retention::MeasuredSlot{"slot-b",digest('f')}};
    const auto baseline=retention::summarize(metadata,nor_policy,ledgers,records,measured,{},job.generic_count);
    const auto& selection=metadata.selection->selections();
    ASSERT_EQ(baseline.at("version"),1);
    EXPECT_FALSE(baseline.contains("manager_registry"));
    file_test::TempRoot manager;
    boot_effect_lab::Clock clock;
    const auto window=boot_effect_lab::window(clock);
    const storage::ConfigBranchRegistryState initial{selection.registry_id,proposed.target.reset_epoch,plan.source_branch_id,active,1,{}, {}};
    const storage::ChangeContext actor{file_test::identifier(70),storage::ChangeSource::service,file_test::identifier(71)};
    {
        storage::ConfigBranchRegistry writer(file_test::files(manager.path));
        ASSERT_EQ(writer.initialize(initial).outcome,storage::StoreOutcome::saved);
        ASSERT_EQ(writer.hold_source(1,plan,actor).outcome,storage::StoreOutcome::saved);
        EXPECT_THROW(registry::RegistryPin(manager.path,::geteuid(),window),registry::RegistryBusy);
        auto busy=baseline;
        retention::append_manager_registry(busy,metadata,ledgers,"slot-a",nullptr,"manager_registry_busy");
        EXPECT_FALSE(busy.at("manager_registry_checked").get<bool>());
        EXPECT_EQ(busy.at("manager_reclamation_blockers"),install::Json::array({"manager_registry_busy"}));
    }
    {
        const registry::RegistryPin pin(manager.path,::geteuid(),window);
        auto report=baseline;
        retention::append_manager_registry(report,metadata,ledgers,"slot-a",&pin,{});
        ASSERT_TRUE(report.at("manager_registry_checked").get<bool>());
        EXPECT_EQ(report.at("manager_reclamation_blockers"),install::Json::array({"source_hold"}));
        const auto& hold=report.at("manager_registry").at("source_hold");
        EXPECT_EQ(hold.at("metadata_reservations"),install::Json::array({job.metadata_id}));
        EXPECT_TRUE(hold.at("active").get<bool>());
        EXPECT_FALSE(report.at("reclamation_authority").get<bool>());
        retention::append_manager_registry(report,metadata,ledgers,"slot-b",&pin,{});
        EXPECT_EQ(report.at("manager_registry").at("status"),"lineage_mismatch");
    }
    const auto reset=file_test::identifier(73);
    {
        storage::ConfigBranchRegistry writer(file_test::files(manager.path));
        ASSERT_EQ(writer.open().outcome,storage::StoreOutcome::loaded);
        auto release=actor;release.trace_id=file_test::identifier(72);
        ASSERT_EQ(writer.release_source(plan,file_test::identifier(74),release).outcome,storage::StoreOutcome::saved);
        ASSERT_EQ(writer.fence_reset({plan.source_branch_id,reset,active,actor}).outcome,storage::StoreOutcome::saved);
    }
    const registry::RegistryPin pin(manager.path,::geteuid(),window);
    auto report=baseline;
    retention::append_manager_registry(report,metadata,ledgers,"slot-a",&pin,{});
    ASSERT_TRUE(report.at("manager_registry_checked").get<bool>());
    EXPECT_EQ(report.at("manager_reclamation_blockers"),install::Json::array({"reset_barrier"}));
    const auto& result=report.at("manager_registry");
    EXPECT_FALSE(result.at("source_hold").at("active").get<bool>());
    EXPECT_EQ(result.at("reset_barrier").at("operation"),reset);
    EXPECT_EQ(result.at("reset_barrier").at("metadata_reservations"),install::Json::array({job.metadata_id}));
}

TEST_F(RaucConfigReservation, ManagerRegistryPinCountsStagingAndRejectsAReplacementWithIdenticalBytes){
    using namespace sbk::edge;
    namespace registry=rauc_config_registry_retention;
    const auto metadata=job.publisher->inspect({},update::RootMetadataRead::read_only);
    const auto& selection=metadata.selection->selections();
    file_test::TempRoot manager,backup;
    {
        storage::ConfigBranchRegistry writer(file_test::files(manager.path));
        ASSERT_EQ(writer.initialize({selection.registry_id,selection.slots.front().reset_epoch,plan.source_branch_id,active,1,{}, {}}).outcome,
                  storage::StoreOutcome::saved);
    }
    const auto staged=manager.path/("registry."+file_test::identifier(75)+".tmp");
    file_test::put(staged,"preserved unfinished registry transaction");
    boot_effect_lab::Clock clock;
    const auto window=boot_effect_lab::window(clock);
    const registry::RegistryPin pin(manager.path,::geteuid(),window);
    ASSERT_EQ(pin.staged_entries(),1U);
    const auto installed=manager.path/"registry.json";
    const auto bytes=file_test::get(installed);
    EXPECT_EQ(pin.sha256(),install::record::sha(bytes));
    std::filesystem::rename(installed,backup.path/"original");
    file_test::put(installed,bytes);
    EXPECT_THROW(pin.check(window),std::runtime_error);
    EXPECT_TRUE(std::filesystem::exists(staged));
}

TEST_F(RaucFixedHealthSlots, ReopensInstalledIntentFromReservedJournalWithoutAnExternalPlanFile){
    make(13,true,mapped::Publisher::Profile::fixed_health);
    const auto open_from_records=[&] {
        return mapped::Publisher::open_installed(session,directory.get(),lease.get(),{},::geteuid(),::getegid());
    };
    EXPECT_THROW(open_from_records(),std::runtime_error);
    const auto intent_inode=DispatchRoot::info(resource_path("journal002")).st_ino;
    installed();
    restart(true);
    const auto reopened=mapped_owner().latest();
    ASSERT_TRUE(reopened&&reopened->receipt);
    EXPECT_EQ(reopened->intent,fixture.installed);
    EXPECT_EQ(reopened->receipt->outcome,install::Readback::installed);
    EXPECT_EQ(DispatchRoot::info(resource_path("journal002")).st_ino,intent_inode);
    EXPECT_EQ(std::distance(std::filesystem::directory_iterator(root),std::filesystem::directory_iterator{}),1);
}
TEST_F(RaucFixedHealthSlots, DisarmOnlyRecoveryAuthenticatesReconstructedPlanAndCannotGrantInstall){
    namespace recovery=sbk::edge::rauc_config_generation_recovery;
    make(13,true,mapped::Publisher::Profile::fixed_health);
    const auto& planned=fixture.installed;
    const auto armed=nor::stamp(sector_for({planned.source},'2','2'),{planned.source});
    const auto durable=disarm::bind(planned,std::string(32,'c'),digest('e'),armed);
    ASSERT_EQ(mapped_owner().prepare_disarm(durable,armed),journal::DisarmBegin::write_required);
    const auto inode=DispatchRoot::info(resource_path("journal001")).st_ino;
    restart();
    const auto observed=observe(planned,planned.target_before_sha256);
    auto settings=install::Json{{"version",4},{"image_bytes",planned.image_bytes},{"job",planned.job},
        {"release_sha256",planned.release_sha256},{"bundle_sha256",planned.bundle_sha256},{"image_sha256",planned.candidate_sha256}};
    const auto reopen=[&]{
        return mapped::Publisher::open_install_recovery(session,directory.get(),lease.get(),
            [&](const auto& recorded){return recovery::restore_disarm_plan(recorded,settings,planned.policy_sha256,
                planned.inventory_sha256,observed);},{},::geteuid(),::getegid());
    };
    settings["image_sha256"]=digest('f');
    EXPECT_THROW(reopen(),std::runtime_error);
    settings["image_sha256"]=planned.candidate_sha256;
    publisher=reopen();
    ASSERT_TRUE(publisher);
    const auto result=recovery::recover_install(mapped_owner(),publisher->planned_install(),observed,[](auto kind){
        EXPECT_EQ(kind,journal::Kind::disarm_receipt);
    });
    EXPECT_EQ(result.at("phase"),"disarmed");
    EXPECT_EQ(result.at("effect_dispatches"),0);
    EXPECT_TRUE(result.at("receipt").at("recovered").get<bool>());
    EXPECT_EQ(DispatchRoot::info(resource_path("journal001")).st_ino,inode);
    EXPECT_THROW(mapped_owner().prepare(planned,observed),std::runtime_error);
}
TEST_F(RaucFixedHealthSlots, InterruptedInstallLeavesPartialImageUnresolvedThenRecordsExactReadbackUnderLostFloor){
    using namespace sbk::edge;
    record_faults=std::make_shared<file_test::FaultControl>();
    record_faults->forward_record_operations=true;
    make(13,true,mapped::Publisher::Profile::fixed_health);
    const auto& planned=fixture.installed;
    const auto durable=disarm::bind(planned,std::string(32,'c'),digest('e'),planned.nor_before);
    const auto preimage=observe(planned,planned.target_before_sha256);
    ASSERT_EQ(mapped_owner().prepare_disarm(durable,durable.before),journal::DisarmBegin::already_disabled);
    (void)mapped_owner().complete_disarm(1,durable.boot,durable.source,durable.after,true,false);
    ASSERT_EQ(mapped_owner().prepare(planned,preimage),journal::Begin::published);
    const auto inode=DispatchRoot::info(resource_path("journal003")).st_ino;
    record_faults->fault=[](auto method,auto,bool after)->std::optional<platform::FileError>{
        if(method=="space"&&!after){return platform::FileError::no_space;}
        return {};
    };
    restart(true);
    const auto recover=[&](std::string sha){
        return rauc_config_generation_recovery::recover_install(mapped_owner(),publisher->planned_install(),observe(planned,sha),
            [](auto kind){EXPECT_EQ(kind,journal::Kind::receipt);});
    };
    EXPECT_EQ(recover(digest('f')).at("phase"),"install_partial");
    ASSERT_FALSE(mapped_owner().latest()->receipt);
    const auto recovered=recover(planned.candidate_sha256);
    EXPECT_EQ(recovered.at("phase"),"installed");
    EXPECT_EQ(recovered.at("effect_dispatches"),0);
    EXPECT_TRUE(recovered.at("receipt").at("recovered").get<bool>());
    EXPECT_EQ(DispatchRoot::info(resource_path("journal003")).st_ino,inode);
    restart(true);
    EXPECT_EQ(recover(planned.candidate_sha256),recovered);
    EXPECT_THROW(recover(planned.target_before_sha256),std::runtime_error);
    EXPECT_THROW(mapped_owner().prepare_activation(fixture.intent,fixture.intent.before),std::runtime_error);
}
TEST_F(RaucFixedHealthSlots, ActivationRecoveryRequiresOriginalWitnessAndCommittedMetadataForEffect){
    namespace recovery=sbk::edge::rauc_activation_recovery;
    begin(13,mapped::Publisher::Profile::fixed_health);
    restart(true);
    auto capacity=mapped_owner().open_mapped_dispatch(1,true);
    ASSERT_FALSE(capacity->published());
    EXPECT_FALSE(recovery::mapped_terminal(activation::Readback::unchanged,false,capacity->published()));
    EXPECT_THROW(recovery::mapped_terminal(activation::Readback::activated,true,capacity->published()),std::runtime_error);
    EXPECT_EQ(session->read("journal-dispatch-marker").state,sbk::edge::update::RootJobRecordState::unused_bytes);
    const auto inode=DispatchRoot::info(resource_path("journal-dispatch-receipt")).st_ino;
    ASSERT_EQ(mapped_owner().prepare_activation_dispatch(1,capacity.get()),journal::Begin::published);
    capacity.reset();
    restart(true);
    capacity=mapped_owner().open_mapped_dispatch(1,true);
    ASSERT_TRUE(capacity->published());
    EXPECT_THROW(recovery::mapped_terminal(activation::Readback::activated,false,capacity->published()),std::runtime_error);
    ASSERT_TRUE(recovery::mapped_terminal(activation::Readback::activated,true,capacity->published()));
    EXPECT_EQ(complete(*capacity,true).outcome,activation::Readback::activated);
    EXPECT_EQ(DispatchRoot::info(resource_path("journal-dispatch-receipt")).st_ino,inode);
}
TEST_F(RaucFixedHealthSlots, PublishAndReopenThroughOriginalSlotsWithoutAddingJournalNames){
    activate_fixed();
    const auto admission_inode=DispatchRoot::info(resource_path("journal-health0-admission")).st_ino;
    const auto receipt_inode=DispatchRoot::info(resource_path("journal-health0-receipt")).st_ino;
    const HealthFixture health(fixture,Slot::b,2,5);
    const auto intent=install::Json::parse(health.health_intent);
    ASSERT_TRUE(admit(health));
    ASSERT_EQ(mapped_plans().publish_intent(intent),journal::Begin::published);
    ASSERT_EQ(mapped_plans().prepare_native(intent,nor::health_preimage_stamp(health.before_sector,{health.running}),
        health.nor,health.running),journal::Begin::published);
    const auto recovery=mapped_plans().recover(health.operation,planned_observation(health,health.sector,health.boot),true);
    EXPECT_EQ(recovery.at("phase"),"confirmed");
    ASSERT_TRUE(mapped_owner().latest_good());
    EXPECT_EQ(mapped_owner().latest_good()->value.operation,health.operation);
    EXPECT_EQ(DispatchRoot::info(resource_path("journal-health0-admission")).st_ino,admission_inode);
    EXPECT_EQ(DispatchRoot::info(resource_path("journal-health0-receipt")).st_ino,receipt_inode);
    EXPECT_EQ(std::distance(std::filesystem::directory_iterator(root),std::filesystem::directory_iterator{}),1);
    restart();
    EXPECT_FALSE(admit(health));
    EXPECT_TRUE(mapped_plans().receipt(health.operation));
    EXPECT_TRUE(mapped_owner().latest_good());
    const auto prefix="healthy-"+health.operation+'-';
    const auto records=sbk::edge::boot_effect_lab::journal_names(directory.get(),journal::native_journal_entries,publisher.get());
    EXPECT_EQ(std::count(records.begin(),records.end(),prefix+"receipt.json"),1);
    EXPECT_EQ(sbk::edge::boot_effect_lab::load_record(directory.get(),prefix+"intent.json",
        sbk::edge::boot_effect_record::Kind::intent,publisher.get()),intent);
    EXPECT_TRUE(sbk::edge::boot_effect_lab::record_exists(directory.get(),prefix+"receipt.json",publisher.get()));
    EXPECT_FALSE(sbk::edge::boot_effect_lab::record_exists(directory.get(),prefix+"outcome.json",publisher.get()));
    const auto resumed=generation_source::capture_sector(directory.get(),lease.get(),health.boot,health.running,
        health.sector,::geteuid(),::getegid(),publisher);
    EXPECT_EQ(resumed.installed,fixture.installed);
    EXPECT_FALSE(resumed.recovery_only);
}
TEST_F(RaucFixedHealthSlots, PreconfirmFallbackReopensAfterEffectBeforeReceipt){
    activate_fixed();
    const HealthFixture source(fixture,fixture.installed.source,2,5);
    const auto capture=[&](std::string_view sector){
        return generation_source::capture_sector(directory.get(),lease.get(),source.boot,source.running,sector,
            ::geteuid(),::getegid(),publisher);
    };
    const auto before=capture(source.before_sector);
    ASSERT_TRUE(before.proves_source_fallback(source.running));
    ASSERT_TRUE(admit(source));
    const auto intent=install::Json::parse(source.health_intent);
    ASSERT_EQ(mapped_plans().publish_intent(intent),journal::Begin::published);
    ASSERT_EQ(mapped_plans().prepare_native(intent,nor::health_preimage_stamp(source.before_sector,{source.running}),
        source.nor,source.running),journal::Begin::published);
    const auto inode=DispatchRoot::info(resource_path("journal-health0-receipt")).st_ino;
    restart(true);
    EXPECT_TRUE(capture(source.sector).proves_source_fallback(source.running));
    EXPECT_EQ(capture(source.sector).binding(),before.binding());
    ASSERT_EQ(mapped_plans().recover(source.operation,planned_observation(source,source.sector,source.boot),true).at("phase"),"confirmed");
    restart(true);
    EXPECT_TRUE(capture(source.sector).proves_source_fallback(source.running));
    EXPECT_EQ(mapped_owner().latest_good()->value.running,source.running);
    EXPECT_FALSE(admit(source));
    EXPECT_EQ(DispatchRoot::info(resource_path("journal-health0-receipt")).st_ino,inode);
}
TEST_F(RaucFixedHealthSlots, FallbackRecoversPendingTargetHealthBeforeConfirmingTheSource){
    activate_fixed();
    const HealthFixture target(fixture,fixture.installed.target,2,5);
    HealthFixture source(fixture,fixture.installed.source,3,5);
    auto observed=slots::variables(target.sector);
    const slots::SlotRoles roles{source.running};
    observed[roles.target().counter]="0";
    observed[roles.source().counter]="1";
    rebase_health(source,observed);
    const auto capture=[&](std::string_view sector){
        return generation_source::capture_sector(directory.get(),lease.get(),source.boot,source.running,sector,
            ::geteuid(),::getegid(),publisher);
    };
    ASSERT_TRUE(admit(target));
    auto intent=install::Json::parse(target.health_intent);
    ASSERT_EQ(mapped_plans().publish_intent(intent),journal::Begin::published);
    ASSERT_EQ(mapped_plans().prepare_native(intent,nor::health_preimage_stamp(target.before_sector,{target.running}),
        target.nor,target.running),journal::Begin::published);
    restart(true);
    const auto provisional=capture(source.before_sector);
    ASSERT_TRUE(provisional.proves_source_fallback(source.running));
    ASSERT_TRUE(provisional.recovery_only);
    ASSERT_THROW(provisional.binding(),std::runtime_error);
    const auto plan=mapped_plans().load(target.operation);
    ASSERT_TRUE(plan);
    auto actual=planned_observation(target,source.before_sector,source.boot);
    actual.running=source.running;
    actual.historical_confirmed=nor::historical_health_stamp(*plan,source.before_sector,source.boot,source.running);
    EXPECT_TRUE(provisional.historical_target_terminal(*plan,actual));
    auto changed=actual;
    changed.marker_operation=std::string(32,'f');
    EXPECT_FALSE(provisional.historical_target_terminal(*plan,changed));
    changed=actual;
    changed.boot=target.boot;
    EXPECT_FALSE(provisional.historical_target_terminal(*plan,changed));
    ASSERT_EQ(mapped_plans().recover(target.operation,actual,true).at("phase"),"historical_confirmed");
    const auto eligible=capture(source.before_sector);
    ASSERT_TRUE(eligible.fallback_observation);
    ASSERT_TRUE(eligible.proves_source_fallback(source.running));
    const fallback_store::Journal fallback_journal(directory.get(),lease.get(),::geteuid(),::getegid(),{},publisher.get());
    ASSERT_EQ(fallback_journal.publish(*eligible.fallback_observation),journal::Begin::published);
    namespace writer=sbk::edge::rauc_config_branch_writer;
    const auto& installed=fixture.installed;
    auto compact=source.boot;
    std::erase(compact,'-');
    const writer::ReleaseConfirmation handoff{compact,source.operation,installed.generation};
    const writer::ReleaseReadback readback{source.running,installed.image_bytes,source.boot,source.sector,
        installed.source_sha256,installed.candidate_sha256};
    const auto release_proof=[&]{return writer::verify_release_journal(directory.get(),lease.get(),readback,request.scope,
        installed.bundle_sha256,publisher,handoff,::geteuid(),::getegid());};
    EXPECT_THROW(release_proof(),std::runtime_error);
    ASSERT_TRUE(admit(source));
    const auto good=confirm(source);
    EXPECT_EQ(good.value.revision,2U);
    EXPECT_EQ(good.value.running,source.running);
    EXPECT_EQ(good.value.nor.target_attempts,0U);
    EXPECT_FALSE(mapped_owner().snapshot().fallback_pending);
    restart(true);
    EXPECT_TRUE(capture(source.sector).proves_source_fallback(source.running));
    EXPECT_EQ(capture(source.sector).binding(),eligible.binding());
    EXPECT_EQ(release_proof(),install::record::sha(good.bytes));
}
TEST_F(RaucFixedHealthSlots, NextGenerationReopensWithPriorProfile3LastGoodAndKeepsBothHistories) {
    namespace update=sbk::edge::update;
    activate_fixed();
    const HealthFixture first(fixture,Slot::b,2,5);
    ASSERT_TRUE(admit(first));
    const auto previous=confirm(first);
    const auto original_request=request;
    const auto original_inode=DispatchRoot::info(resource_path("journal-health0-good")).st_ino;
    const auto original_path=resource_path("journal-health0-good");
    const auto first_install=fixture.installed;
    publisher.reset();
    session.reset();

    fixture=ActivationFixture(Slot::b);
    auto& planned=fixture.installed;
    planned.generation=2;
    planned.job=std::string(32,'3');
    planned.boot=first.boot;
    planned.source_sha256=first_install.candidate_sha256;
    planned.target_before_sha256=first_install.source_sha256;
    planned.candidate_sha256=digest('f');
    auto before=slots::variables(first.sector);
    before.at("BOOT_A_LEFT")="0";
    fixture.before=seal_state(before);
    planned.nor_before=nor::stamp(fixture.before,{Slot::b});
    const auto uses_prior=[&] {
        return mapped::Retained::open(*store,request.scope.reservation_id,directory.get(),lease.get(),
            {},::geteuid(),::getegid());
    };
    auto next=original_request.scope;
    next.reservation_id=std::string(32,'5');next.job_id=planned.job;next.installation_operation=planned.job;
    next.source_slot="B";next.target_slot="A";next.generation=2;
    request=mapped::Publisher::request(next,13,profile);
    const auto history=uses_prior();
    ASSERT_TRUE(history);
    const auto preflight=sbk::edge::root_reader_inventory::capture(directory.get(),lease.get(),{},::geteuid(),::getegid(),
        sbk::edge::root_reader_inventory::FormatSet::fallback_install,history.get());
    EXPECT_EQ(preflight.latest_generation,1U);
    planned.inventory_sha256=preflight.sha256;
    auto opened=store->create(request); ASSERT_TRUE(opened.ok());
    session=std::move(opened.session);
    publisher=std::make_shared<mapped::Publisher>(session,directory.get(),lease.get(),planned,true,::geteuid(),::getegid(),profile,history);
    {
        const auto owner=mapped_owner();
        const auto preimage=nor::stamp(first.sector,{Slot::b});
        const auto disarmed=disarm::bind(planned,std::string(32,'9'),digest('e'),preimage);
        EXPECT_THROW(owner.prepare_disarm(disarmed,preimage),std::runtime_error);
        const auto bound=disarm::bind(planned,std::string(32,'9'),install::record::sha(previous.bytes),preimage);
        ASSERT_EQ(owner.prepare_disarm(bound,preimage),journal::DisarmBegin::write_required);
        const auto receipt=owner.complete_disarm(2,planned.boot,planned.source,planned.nor_before,true,false);
        ASSERT_EQ(receipt.outcome,disarm::DisarmReadback::disabled);
        ASSERT_EQ(owner.prepare(planned,observe(planned,planned.target_before_sha256)),journal::Begin::published);
        fixture.installed_receipt=owner.complete(2,observe(planned,planned.candidate_sha256),true,false);
        const auto active=activation_guard::expected_state(planned,std::string(32,'4'),slots::variables(fixture.before));
        fixture.after=seal_state(active);
        fixture.intent=activation::bind(install::encode_intent(planned),install::encode_receipt(fixture.installed_receipt),
            std::string(32,'4'),nor::activation_stamp(fixture.after,{Slot::b}),2);
        ASSERT_EQ(owner.prepare_activation(fixture.intent,fixture.intent.before),journal::Begin::published);
        auto dispatch=owner.open_mapped_dispatch(2);
        ASSERT_EQ(owner.prepare_activation_dispatch(2,dispatch.get()),journal::Begin::published);
        (void)owner.complete_activation(2,planned.boot,planned.source,fixture.intent.after,true,false,dispatch.get());
    }
    const HealthFixture confirmed(fixture,Slot::a,3,5);
    ASSERT_TRUE(admit(confirmed));
    const auto good2=confirm(confirmed);
    const auto all=publisher->logical_records();
    const std::string old_leaf="last-good-1-1.json";
    EXPECT_EQ(all.at(old_leaf),previous.bytes);
    EXPECT_THROW(publisher->publish(old_leaf,previous.bytes,{},{}),std::runtime_error);
    EXPECT_EQ(DispatchRoot::info(original_path).st_ino,original_inode);
    publisher.reset();
    session.reset();
    store.reset();
    store=std::make_unique<update::RootJobRecordStore>(file_test::files(record_root.path));
    opened=store->open(request,{},update::RootJobRecordSpace::reserved_only);ASSERT_TRUE(opened.ok());
    session=std::move(opened.session);
    EXPECT_THROW(mapped::Publisher::open_installed(session,directory.get(),lease.get(),{},::geteuid(),::getegid()),std::runtime_error);
    publisher=mapped::Publisher::open_installed(session,directory.get(),lease.get(),{},::geteuid(),::getegid(),uses_prior());
    ASSERT_TRUE(mapped_owner().latest_good());
    EXPECT_EQ(mapped_owner().latest_good()->bytes,good2.bytes);
    EXPECT_EQ(publisher->logical_records(),all);
    EXPECT_EQ(std::distance(std::filesystem::directory_iterator(root),std::filesystem::directory_iterator{}),1);
    const file_test::TempRoot backup;
    const auto held=backup.path/"old-good";
    std::filesystem::rename(original_path,held);
    file_test::put(original_path,file_test::get(held));
    EXPECT_THROW(uses_prior(),std::runtime_error);
    std::filesystem::rename(held,original_path);
    EXPECT_EQ(uses_prior()->logical_records().at(old_leaf),previous.bytes);
    publisher.reset();session.reset();
    const auto catalogue=store->inspect_inventory();
    ASSERT_TRUE(catalogue.ok());ASSERT_EQ(catalogue.jobs.size(),2U);
    const auto retained=mapped::Retained::open(*store,{},directory.get(),lease.get(),{},::geteuid(),::getegid());
    ASSERT_TRUE(retained);
    const auto journal=inventory::capture(directory.get(),lease.get(),{},::geteuid(),::getegid(),
        inventory::FormatSet::fallback_install,retained.get());
    ASSERT_TRUE(journal.install);
    EXPECT_FALSE(journal.install->pending);
    EXPECT_EQ(journal.latest_generation,2U);
    EXPECT_EQ(retained->logical_records(),all);
}
TEST_F(RaucFixedHealthSlots, CommittedRetirementReplaysWithMissingReservationsAndRejectsReplacement) {
    namespace storage = sbk::edge::storage;
    namespace update = sbk::edge::update;
    using sbk::edge::boot_effect_lab::Clock;
    const auto id = [](unsigned n) { return file_test::identifier(n); };
    LineageFixture example;
    auto payload = example.payload;
    auto& slots = example.selection.slots;
    for (std::size_t index = 0; index < slots.size(); ++index) {
        auto& slot = slots[index];
        slot.install_generation = 6 + index;
        slot.install_operation_id = slot.job_id = id(64 + static_cast<unsigned>(index));
        example.context.slots[index] = LineageFixture::lineage_for(slot);
    }
    payload.context = *storage::encode_config_install_context(example.context);
    payload.selection = *storage::encode_config_branch_selections(example.selection);
    payload.retirement = lineage::RetirementPlan{3, {}, {}};
    store = std::make_unique<update::RootJobRecordStore>(file_test::files(record_root.path));
    for (unsigned generation : {4U, 5U}) {
        const auto job = generation == 5 ? example.installed.installed.job : id(50);
        const update::RootJobRecordRequest reservation{
            {id(50 + generation), job, job, "A", "B", digest('c'), id(51), generation, 1},
            {{"proof", 512}}};
        auto opened = store->create(reservation);
        ASSERT_TRUE(opened.ok());
        ASSERT_TRUE(opened.session->put("proof", "original record").ok());
        const auto binding = opened.session->inspect_retention_binding();
        ASSERT_TRUE(binding.ok() && binding.binding);
        payload.retirement->reservations.push_back({generation, job, reservation.scope.reservation_id, id(60 + generation),
            *binding.binding, {{2, 1}, {2, 2}, {2, generation * 2}, {2, generation * 2 + 1}, digest('d')}});
    }
    auto incomplete = payload;
    incomplete.retirement->reservations.erase(incomplete.retirement->reservations.begin());
    EXPECT_THROW(LineageFixture::verify(incomplete), std::runtime_error);

    file_test::TempRoot checkpoint_root, saved;
    file_test::files(checkpoint_root.path).reset();
    Clock clock;
    const auto bytes = lineage::encode(payload);
    file_test::put(checkpoint_root.path / lineage::banks.at(0), bytes);
    file_test::put(checkpoint_root.path / lineage::active_file,
        lineage::encode_head({0, payload.revision, install::record::sha(bytes)}));
    const auto checkpoint = std::make_shared<lineage::Reader>(checkpoint_root.path, sbk::edge::boot_effect_lab::window(clock));
    const auto reopen = [&] {
        return mapped::Retained::open(*store, {}, directory.get(), lease.get(), {}, ::geteuid(), ::getegid(), checkpoint);
    };
    ASSERT_EQ(reopen()->committed_checkpoint()->generation, 5U);

    const auto path = [&](std::size_t index) {
        return record_root.path / ("job-" + payload.retirement->reservations[index].record_id);
    };
    auto retiring = path(0);
    retiring += ".retiring";
    std::filesystem::rename(path(0), retiring);
    EXPECT_FALSE(store->open_retained({}).ok());
    const auto partial = reopen();
    EXPECT_EQ(partial->committed_checkpoint()->boundary.state().latest_good->bytes,
        payload.witnesses.at("last-good-5-1.json"));
    EXPECT_TRUE(partial->logical_records().empty());
    const auto& first=payload.retirement->reservations.front();
    ASSERT_TRUE(store->reclaim_retired({first.record_id,first.records}).ok());
    EXPECT_FALSE(std::filesystem::exists(retiring));
    EXPECT_TRUE(reopen()->logical_records().empty());

    const auto record = path(1) / "r000.bin";
    const auto original = file_test::get(record);
    std::filesystem::rename(record, saved.path / "original");
    file_test::put(record, original);
    EXPECT_THROW(reopen(), std::runtime_error);
    std::filesystem::rename(path(1), saved.path / "second");
    EXPECT_TRUE(reopen()->logical_records().empty());
}

TEST_F(RaucFixedHealthSlots, CheckpointReplaysThroughMappedPublicationWithOrWithoutTheFullPrefix) {
    using sbk::edge::update::RootJobRecordSpace;
    activate_fixed();
    const HealthFixture first(fixture, Slot::b, 2, 5);
    ASSERT_TRUE(admit(first));
    const auto previous = confirm(first);
    const auto original = request.scope;
    const auto old_path = resource_path("journal-health0-good").parent_path();
    const auto first_install = fixture.installed;
    const auto all = publisher->logical_records();
    publisher.reset();
    session.reset();

    const LineageFixture example;
    auto payload = example.payload;
    payload.generation = 1;
    payload.last_good_sha256 = install::record::sha(previous.bytes);
    payload.witnesses.clear();
    for (const auto& [name, bytes] : all) {
        if (name.starts_with("disarm-") || name.starts_with("install-") || name.starts_with("activation-") ||
            name == "last-good-1-1.json" || name == "healthy-" + first.operation + "-intent.json" ||
            name == "healthy-" + first.operation + "-receipt.json") {
            payload.witnesses.emplace(name, bytes);
        }
    }
    sbk::edge::boot_effect_lab::Clock clock;
    const auto publish_checkpoint = [&](const auto& path, const lineage::Payload& active) {
        file_test::files(path).reset();
        const auto bytes = lineage::encode(active);
        file_test::put(path / lineage::banks.at(0), bytes);
        file_test::put(path / lineage::active_file, lineage::encode_head({0, active.revision, install::record::sha(bytes)}));
        return std::make_shared<lineage::Reader>(path, sbk::edge::boot_effect_lab::window(clock));
    };
    file_test::TempRoot checkpoint_root, incomplete_root, saved;
    const auto checkpoint = publish_checkpoint(checkpoint_root.path, payload);
    const auto incomplete = publish_checkpoint(incomplete_root.path, example.payload);
    const auto reopen = [&](const auto& selected) {
        return mapped::Retained::open(*store, request.scope.reservation_id, directory.get(), lease.get(),
            {}, ::geteuid(), ::getegid(), selected);
    };

    constexpr std::uint32_t successor_generation = 2;
    auto scope = original;
    scope.reservation_id = std::string(32, '5');
    scope.generation = successor_generation;
    scope.job_id = scope.installation_operation = std::string(32, '3');
    scope.source_slot = "B";
    scope.target_slot = "A";
    request = mapped::Publisher::request(scope, 13, profile);
    EXPECT_THROW(reopen(incomplete), std::runtime_error);
    const auto with_prefix = reopen(checkpoint);
    const auto capture = [&](sbk::edge::rauc_record_publication::Publisher* source) {
        return inventory::capture(directory.get(), lease.get(), {}, ::geteuid(), ::getegid(),
            inventory::FormatSet::fallback_install, source);
    };
    const auto preflight = capture(with_prefix.get());
    EXPECT_EQ(preflight.entries, 1U);
    EXPECT_EQ(preflight.latest_generation, 1U);
    EXPECT_EQ(preflight.checkpoint_sha256, checkpoint->checkpoint()->sha256);
    EXPECT_EQ(store->inspect_inventory().jobs.size(), 1U);

    const auto held_prefix = saved.path / old_path.filename();
    std::filesystem::rename(old_path, held_prefix);
    const auto no_prefix = reopen(checkpoint);
    EXPECT_EQ(capture(no_prefix.get()).sha256, preflight.sha256);
    auto planned = intent_for(Slot::b);
    planned.generation = successor_generation;
    planned.job = scope.job_id;
    planned.boot = first.boot;
    planned.source_sha256 = first_install.candidate_sha256;
    planned.target_before_sha256 = first_install.source_sha256;
    planned.candidate_sha256 = digest('f');
    planned.inventory_sha256 = preflight.sha256;
    auto before = slots::variables(first.sector);
    before.at("BOOT_A_LEFT") = "0";
    planned.nor_before = nor::stamp(seal_state(before), {Slot::b});
    auto opened = store->create(request);
    ASSERT_TRUE(opened.ok());
    session = std::move(opened.session);
    publisher = std::make_shared<mapped::Publisher>(session, directory.get(), lease.get(), planned, true,
        ::geteuid(), ::getegid(), profile, no_prefix);
    {
        const auto owner = mapped_owner();
        ASSERT_TRUE(owner.latest_good());
        EXPECT_EQ(owner.latest_good()->bytes, previous.bytes);
        const auto preimage = nor::stamp(first.sector, {Slot::b});
        const auto wrong = disarm::bind(planned, std::string(32, '9'), digest('e'), preimage);
        EXPECT_THROW(owner.prepare_disarm(wrong, preimage), std::runtime_error);
        const auto bound = disarm::bind(planned, std::string(32, '9'), payload.last_good_sha256, preimage);
        ASSERT_EQ(owner.prepare_disarm(bound, preimage), journal::DisarmBegin::write_required);
        ASSERT_EQ(owner.complete_disarm(2, planned.boot, planned.source, planned.nor_before, true, false).outcome,
            disarm::DisarmReadback::disabled);
        ASSERT_EQ(owner.prepare(planned, observe(planned, planned.target_before_sha256)), journal::Begin::published);
        (void)owner.complete(2, observe(planned, planned.candidate_sha256), true, false);
    }
    const auto installed = capture(publisher.get());
    EXPECT_EQ(installed.entries, 5U);
    EXPECT_EQ(installed.latest_generation, 2U);
    EXPECT_FALSE(publisher->logical_records().contains("last-good-1-1.json"));
    publisher.reset();
    session.reset();

    opened = store->open(request, {}, RootJobRecordSpace::reserved_only);
    ASSERT_TRUE(opened.ok());
    session = std::move(opened.session);
    EXPECT_THROW(mapped::Publisher::open_installed(session, directory.get(), lease.get(), {}, ::geteuid(), ::getegid()),
        std::runtime_error);
    publisher = mapped::Publisher::open_installed(session, directory.get(), lease.get(), {}, ::geteuid(), ::getegid(),
        reopen(checkpoint));
    ASSERT_TRUE(mapped_owner().snapshot().previous_good);
    EXPECT_EQ(mapped_owner().snapshot().previous_good->bytes, previous.bytes);
    EXPECT_EQ(capture(publisher.get()).sha256, installed.sha256);
    publisher.reset();
    session.reset();
    std::filesystem::rename(held_prefix, old_path);
    const auto catalogue = store->inspect_inventory();
    ASSERT_TRUE(catalogue.ok());
    EXPECT_EQ(catalogue.jobs.size(), 2U);
    opened = store->open(request, {}, RootJobRecordSpace::reserved_only);
    ASSERT_TRUE(opened.ok());
    session = std::move(opened.session);
    publisher = mapped::Publisher::open_installed(session, directory.get(), lease.get(), {}, ::geteuid(), ::getegid(),
        reopen(checkpoint));
    EXPECT_EQ(capture(publisher.get()).sha256, installed.sha256);
}

TEST_F(RaucFixedHealthSlots, ReleaseHealthProofRequiresCurrentTargetBootAndExactDurableLineage){
    namespace writer=sbk::edge::rauc_config_branch_writer;
    activate_fixed();
    const auto& installed=fixture.installed;
    const HealthFixture health(fixture,installed.target,2,5);
    const writer::ReleaseReadback actual{installed.target,installed.image_bytes,health.boot,health.sector,
        installed.candidate_sha256,installed.source_sha256};
    const auto& scope=session->request().scope;
    const auto capture=[&](const auto& readback,const auto& expected,std::string_view bundle){
        return writer::verified_release_health(mapped_owner().snapshot(),readback,expected,bundle);
    };
    EXPECT_THROW(capture(actual,scope,installed.bundle_sha256),std::runtime_error);
    ASSERT_TRUE(admit(health));
    const auto good=confirm(health);
    EXPECT_EQ(capture(actual,scope,installed.bundle_sha256),install::record::sha(good.bytes));
    const auto expected=request.scope;
    restart(true);
    EXPECT_EQ(capture(actual,expected,installed.bundle_sha256),install::record::sha(good.bytes));
    auto later=actual;later.boot=HealthFixture(fixture,installed.target,3,5).boot;
    EXPECT_THROW(capture(later,expected,installed.bundle_sha256),std::runtime_error);
    auto other=actual;other.running=installed.source;
    EXPECT_THROW(capture(other,expected,installed.bundle_sha256),std::runtime_error);
    auto modified=actual;auto vars=slots::variables(actual.sector);vars["UNRELATED"]="changed";modified.sector=seal_state(vars);
    EXPECT_THROW(capture(modified,expected,installed.bundle_sha256),std::runtime_error);
    auto wrong_job=expected;wrong_job.job_id=std::string(32,'f');
    EXPECT_THROW(capture(actual,wrong_job,installed.bundle_sha256),std::runtime_error);
    EXPECT_THROW(capture(actual,expected,digest('f')),std::runtime_error);
}

TEST(RaucBranchAbandonment, RootStoresShareTheProtectedOptInFence) {
    namespace writer=sbk::edge::rauc_config_branch_writer;
    file_test::TempRoot context,selection,jobs,records,fence,unprovisioned;
    for(const auto* root:{&context,&selection,&jobs,&records,&fence}){
        ASSERT_TRUE(file_test::files(root->path));
    }
    nlohmann::json config{
        {"metadata",{{"context_root",context.path.string()},{"selection_root",selection.path.string()},
            {"jobs_root",jobs.path.string()},{"reservation_id",file_test::identifier(51)}}},
        {"records",{{"root",records.path.string()},{"reservation_id",file_test::identifier(52)},{"generic_count",32U}}}};
    {
        const auto legacy=writer::open_job_storage(config);
        EXPECT_FALSE(legacy.publisher->abandonment_index());
        EXPECT_FALSE(legacy.records->abandonment_index());
    }
    auto& record_policy=config.at("records");
    record_policy["abandonment_root"]=fence.path.string();
    {
        const auto opted_in=writer::open_job_storage(config);
        ASSERT_TRUE(opted_in.publisher->abandonment_index());
        EXPECT_EQ(opted_in.publisher->abandonment_index(),opted_in.records->abandonment_index());
        EXPECT_FALSE(std::filesystem::exists(fence.path/"index.json"));
    }
    for(const auto* unsafe:{&context,&records,&unprovisioned}){
        record_policy["abandonment_root"]=unsafe->path.string();
        EXPECT_THROW(writer::open_job_storage(config),std::runtime_error);
    }
}

TEST(RaucBranchAbandonment, OnlyExactTerminalReceiptPinsTheCancelledStage) {
    if(::getuid()||::getgid()||::geteuid()||::getegid()){GTEST_SKIP()<<"requires isolated Root ownership";}
    namespace b8=sbk::edge::rauc_config_branch_abandonment;
    namespace native=sbk::edge::platform::linux;
    file_test::TempRoot owner;
    const auto stage=owner.path/"candidate";
    file_test::put(owner.path/"candidate.ota-lock","");
    file_test::put(owner.path/"plan.json","exact protected plan bytes");
    sbk::edge::boot_effect_lab::Clock clock;
    const auto window=sbk::edge::boot_effect_lab::window(clock);
    const auto plan=native::read_pinned_configuration({owner.path,"plan.json",0},window);
    ASSERT_TRUE(plan.configuration);
    native::ArtifactIdentity artifact{};
    artifact.job.fill(7);artifact.sha256.fill(8);artifact.bytes=4096;
    const auto job=sbk::edge::boot_effect_lab::hs(artifact.job);
    b8::ReservedPreimages candidate{};
    candidate.plan.plan.job_id=job;
    candidate.plan.input=plan.configuration;
    const auto marker=owner.path/"candidate.ota-job";
    nlohmann::json receipt{{"format","sbk.edge.cow-staged-job.v1"},{"job",job},{"bundle_bytes",artifact.bytes},
        {"bundle_sha256",sbk::edge::boot_effect_lab::hs(artifact.sha256)},
        {"plan_sha256",sbk::edge::boot_effect_record::sha(plan.configuration->bytes())},{"phase","cancelled"}};
    for(const auto* phase:{"installing","cancel_pending","cancelled_after_install","recovery_required"}){
        auto evidence=receipt;evidence["phase"]=phase;
        file_test::put(marker,evidence.dump());
        EXPECT_THROW((void)b8::CancelledStage(stage,artifact,candidate,window),std::runtime_error);
    }
    auto mismatched=receipt;mismatched["plan_sha256"]=std::string(64,'a');
    file_test::put(marker,mismatched.dump());
    EXPECT_THROW((void)b8::CancelledStage(stage,artifact,candidate,window),std::runtime_error);
    file_test::put(marker,receipt.dump());
    const b8::CancelledStage proof(stage,artifact,candidate,window);
    EXPECT_NO_THROW(proof.check(window));
    EXPECT_THROW((void)b8::CancelledStage(stage,artifact,candidate,window),std::runtime_error);
    receipt["phase"]="installing";
    file_test::put(marker,receipt.dump());
    // Replacement detection alone is insufficient for same-inode edits.
    EXPECT_THROW(proof.check(window),std::runtime_error);
}

TEST(RaucBranchAbandonment, ManagerWorkerChannelRejectsWrongPeerTruncationAndStoppedWork) {
    using sbk::edge::boot_effect_lab::Child;
    using sbk::edge::boot_effect_lab::Fd;
    using sbk::edge::rauc_config_branch_abandonment::ManagerWorkerChannelTestAccess;
    using sbk::edge::storage::FileOperation;
    using namespace std::chrono_literals;
    using Clock=std::chrono::steady_clock;
    int ends[2];
    ASSERT_EQ(::socketpair(AF_UNIX,SOCK_SEQPACKET|SOCK_CLOEXEC|SOCK_NONBLOCK,0,ends),0);
    Fd parent(ends[0]),peer(ends[1]);
    const int credentials=1;
    ASSERT_EQ(::setsockopt(parent.get(),SOL_SOCKET,SO_PASSCRED,&credentials,sizeof(credentials)),0);
    const auto uid=::getuid();
    const auto gid=::getgid();
    const FileOperation work{Clock::now()+2s,{}};
    Child sender;
    sender.pid=::fork();
    ASSERT_GE(sender.pid,0);
    if(sender.pid==0){
        parent.reset();
        const bool first=ManagerWorkerChannelTestAccess::request(peer.get());
        const bool second=ManagerWorkerChannelTestAccess::request(peer.get());
        const bool third=ManagerWorkerChannelTestAccess::request(peer.get());
        const std::array<unsigned char,2> too_long{1,0};
        const bool sent=::send(peer.get(),too_long.data(),too_long.size(),MSG_NOSIGNAL)==2;
        ::_exit(first&&second&&third&&sent?0:1);
    }
    peer.reset();
    const auto authorized=[&](pid_t pid,uid_t euid,gid_t egid,const FileOperation& op){
        return ManagerWorkerChannelTestAccess::authorized(parent.get(),pid,euid,egid,op);
    };
    EXPECT_TRUE(authorized(sender.pid,uid,gid,work));
    EXPECT_THROW(authorized(::getpid(),uid,gid,work),std::runtime_error);
    EXPECT_THROW(authorized(sender.pid,uid^1U,gid,work),std::runtime_error);
    EXPECT_THROW(authorized(sender.pid,uid,gid,work),std::runtime_error);
    EXPECT_EQ(sender.join(work.deadline),0);
    EXPECT_THROW(authorized(sender.pid,uid,gid,work),std::runtime_error);
    std::stop_source stopped;
    stopped.request_stop();
    EXPECT_THROW(authorized(sender.pid,uid,gid,{Clock::now()+2s,stopped.get_token()}),std::runtime_error);
    EXPECT_THROW(authorized(sender.pid,uid,gid,{Clock::now()-1ms,{}}),std::runtime_error);
}

TEST_F(RaucFixedHealthSlots, PreparedReleasePinsItsReadersAndRechecksPhysicalJournalWithoutIssuingAuthority){
    namespace writer=sbk::edge::rauc_config_branch_writer;
    namespace update=sbk::edge::update;
    struct Clock final:update::UpdateClock {
        std::optional<update::ClockPair> now() const noexcept override{return update::ClockPair{100,100};}
    } clock;
    const update::UpdateWindow window{clock,{100,100},1000,5,{}};
    activate_fixed();
    const auto& installed=fixture.installed;
    const HealthFixture health(fixture,installed.target,2,5);
    ASSERT_TRUE(admit(health));
    (void)confirm(health);
    const writer::ReleaseReadback actual{installed.target,installed.image_bytes,health.boot,health.sector,
        installed.candidate_sha256,installed.source_sha256};
    const auto good_path=resource_path("journal-health0-good");
    const auto prepared=writer::ReleaseProofIssuer::prepare(directory.get(),lease.get(),actual,session,
        installed.bundle_sha256,window,{},{},::geteuid(),::getegid());
    ASSERT_TRUE(prepared);
    EXPECT_TRUE(prepared->journal_unchanged(window));
    EXPECT_THROW(writer::ReleaseProofIssuer::issue(prepared,{},{},{},window),std::runtime_error);

    publisher.reset();session.reset();directory=journal::Fd();lease=journal::Fd();
    EXPECT_TRUE(prepared->journal_unchanged(window));
    auto changed=file_test::get(good_path);
    ASSERT_GT(changed.size(),80U);
    changed[80]^=1;
    file_test::put(good_path,changed);
    EXPECT_FALSE(prepared->journal_unchanged(window));
}
TEST_F(RaucFixedHealthSlots, PreparedReleaseCannotRenewItsOriginalWindowOrDiscardCancellation){
    namespace writer=sbk::edge::rauc_config_branch_writer;
    namespace update=sbk::edge::update;
    struct Clock final:update::UpdateClock {
        update::ClockPair value{100,100};
        std::optional<update::ClockPair> now() const noexcept override{return value;}
    } clock,other_clock;
    const update::UpdateWindow original{clock,{100,100},1000,5,{}};
    std::stop_source cancellation;
    const update::UpdateWindow cancellable{clock,{100,100},1000,5,cancellation.get_token()};
    activate_fixed();
    const auto& installed=fixture.installed;
    const HealthFixture health(fixture,installed.target,2,5);
    ASSERT_TRUE(admit(health));
    (void)confirm(health);
    const writer::ReleaseReadback actual{installed.target,installed.image_bytes,health.boot,health.sector,
        installed.candidate_sha256,installed.source_sha256};
    const auto prepare=[&](const auto& window){
        return writer::ReleaseProofIssuer::prepare(directory.get(),lease.get(),actual,session,
            installed.bundle_sha256,window,{},{},::geteuid(),::getegid());
    };
    const auto prepared=prepare(original),stoppable=prepare(cancellable);
    clock.value={200,200};
    const update::UpdateWindow narrowed{clock,{200,200},900,5,{}};
    ASSERT_TRUE(prepared->journal_unchanged(narrowed));
    ASSERT_TRUE(stoppable->journal_unchanged(narrowed));
    cancellation.request_stop();
    EXPECT_FALSE(stoppable->journal_unchanged(narrowed));
    EXPECT_TRUE(prepared->journal_unchanged(narrowed));
    EXPECT_FALSE(prepared->journal_unchanged({clock,{200,200},1100,5,{}}));
    EXPECT_FALSE(prepared->journal_unchanged({clock,{99,99},900,5,{}}));
    EXPECT_FALSE(prepared->journal_unchanged({clock,{200,200},900,6,{}}));
    other_clock.value=clock.value;
    EXPECT_FALSE(prepared->journal_unchanged({other_clock,{200,200},900,5,{}}));
    clock.value={200,211};
    EXPECT_FALSE(prepared->journal_unchanged({clock,{200,211},900,5,{}}));
    clock.value={1000,1000};
    EXPECT_FALSE(prepared->journal_unchanged(original));
    EXPECT_FALSE(prepared->journal_unchanged({clock,{1000,1000},2000,5,{}}));
}
TEST_F(RaucFixedHealthSlots, FallbackReleaseRequiresTheSameBootExhaustionAndHealthHandoff){
    namespace writer=sbk::edge::rauc_config_branch_writer;
    activate_fixed();
    const auto& installed=fixture.installed;
    const HealthFixture source(fixture,installed.source,2,5);
    auto compact=source.boot;
    std::erase(compact,'-');
    const writer::ReleaseConfirmation handoff{compact,source.operation,installed.generation};
    const writer::ReleaseReadback readback{installed.source,installed.image_bytes,source.boot,source.sector,
        installed.source_sha256,installed.candidate_sha256};
    const auto verify=[&](const auto& actual,const std::optional<writer::ReleaseConfirmation>& expected){
        return writer::verify_release_journal(directory.get(),lease.get(),actual,request.scope,
            installed.bundle_sha256,publisher,expected,::geteuid(),::getegid());
    };
    EXPECT_THROW(verify(readback,handoff),std::runtime_error);
    ASSERT_TRUE(admit(source));
    const auto good=confirm(source);
    EXPECT_THROW(verify(readback,{}),std::runtime_error);
    EXPECT_EQ(verify(readback,handoff),install::record::sha(good.bytes));
    restart(true);
    EXPECT_EQ(verify(readback,handoff),install::record::sha(good.bytes));
    auto changed=handoff;
    changed.operation=std::string(32,'e');
    EXPECT_THROW(verify(readback,changed),std::runtime_error);
    changed=handoff;
    changed.boot=std::string(32,'e');
    EXPECT_THROW(verify(readback,changed),std::runtime_error);
    changed=handoff;
    ++changed.generation;
    EXPECT_THROW(verify(readback,changed),std::runtime_error);
    auto actual=readback;
    std::swap(actual.running_image_sha256,actual.other_image_sha256);
    EXPECT_THROW(verify(actual,handoff),std::runtime_error);
    actual=readback;
    auto state=slots::variables(actual.sector);
    state[slots::SlotRoles{installed.source}.target().counter]="1";
    actual.sector=seal_state(state);
    EXPECT_THROW(verify(actual,handoff),std::runtime_error);
}
TEST_F(RaucFixedHealthSlots, SourceReleaseReadsAClosedRollingHeadForTargetAndFallback){
    namespace writer = sbk::edge::rauc_config_branch_writer;
    activate_fixed();
    const auto& installed = fixture.installed;
    const auto activation_records = publisher->logical_records();
    sbk::edge::boot_effect_lab::Clock clock;
    for (const bool fallback : {false, true}) {
        SCOPED_TRACE(fallback);
        file_test::TempRoot window_root;
        file_test::files(window_root.path).reset();
        const auto operation = [&] { return sbk::edge::boot_effect_lab::window(clock); };
        auto store = health_window::Store::create(window_root.path, installed, operation());
        (void)store->publish({}, health_window::Publisher::initial(activation_records, installed), operation());
        auto rolling = std::make_shared<health_window::Publisher>(health_window::Publisher::StorageOnlyLab::explicit_fixture,
            directory.get(), lease.get(), std::move(store), installed, ::geteuid(), ::getegid());
        const auto admit = [&](const HealthFixture& health) {
            auto boot = health.boot;
            std::erase(boot, '-');
            const auto context = install::Json::parse(health.health_intent).at("context");
            const auto bytes = install::Json{{"format", "sbk.edge.native-health-admission"}, {"version", 1},
                {"native_sha256", context.at("native_admission_sha256")}, {"admission", context.at("admission")}}.dump();
            return rolling->publish("health-admission-" + boot + ".json", bytes, {}, {});
        };
        const auto current = fallback ? installed.source : installed.target;
        const HealthFixture health(fixture, current, 2, 5);
        auto boot = health.boot;
        std::erase(boot, '-');
        const auto handoff = fallback ? std::optional(writer::ReleaseConfirmation{boot, health.operation, installed.generation}) : std::nullopt;
        const writer::ReleaseReadback actual{current, installed.image_bytes, health.boot, health.sector,
            fallback ? installed.source_sha256 : installed.candidate_sha256, fallback ? installed.candidate_sha256 : installed.source_sha256};
        const auto verify = [&](const auto& view) {
            return writer::verify_release_journal(directory.get(), lease.get(), actual, request.scope, installed.bundle_sha256,
                view, handoff, ::geteuid(), ::getegid());
        };
        EXPECT_THROW(verify(rolling), std::exception);
        ASSERT_TRUE(admit(health));
        {
            const plan_store::Journal plans(directory.get(), lease.get(), ::geteuid(), ::getegid(), {},
                journal::FallbackPolicy::supported, rolling.get());
            const auto intent = install::Json::parse(health.health_intent);
            (void)plans.publish_intent(intent);
            (void)plans.prepare_native(intent, nor::health_preimage_stamp(health.before_sector, {current}), health.nor, current);
            (void)plans.publish_receipt(install::Json::parse(health_plan::expected_receipt(health.health_intent)));
        }
        std::string last_good;
        {
            const journal::Journal history(directory.get(), lease.get(), journal::DisarmPolicy::required,
                ::geteuid(), ::getegid(), {}, journal::FallbackPolicy::supported, rolling);
            last_good = history.record_good(installed.generation, health.boot, current, health.operation, health.nor).bytes;
        }
        (void)rolling->compact(operation());
        rolling.reset();
        const auto open_read_only = [&] {
            auto reopened = std::make_unique<health_window::Store>(window_root.path, installed, operation());
            return health_window::Publisher::open_read_only(directory.get(), lease.get(), std::move(reopened), installed,
                activation_records, ::geteuid(), ::getegid());
        };
        auto read_only=open_read_only();
        EXPECT_EQ(verify(read_only), install::record::sha(last_good));
        const auto window=operation();
        auto pin=read_only->pin_release_source(window);
        const auto activation=publisher->pin_activation_source(window,writer::release_journal_work(window));
        ASSERT_EQ(activation->records(),activation_records);
        EXPECT_NO_THROW(publisher->check_activation_source(*activation,window,writer::release_journal_work(window)));
        EXPECT_NO_THROW(read_only->check_release_source(*pin,window));
        std::stop_source stop;
        stop.request_stop();
        EXPECT_THROW(read_only->check_release_source(*pin,{clock,window.issued,window.deadline_ms,window.suspend_ms,stop.get_token()}),
            std::runtime_error);
        EXPECT_THROW(read_only->check_release_source(*pin,{clock,window.issued,window.deadline_ms+1,window.suspend_ms,{}}),
            std::runtime_error);
        const auto head=window_root.path/"head.bin";
        auto bytes=file_test::get(head);
        ASSERT_GT(bytes.size(),80U);
        bytes[80]^=1;
        file_test::put(head,bytes);
        EXPECT_THROW(read_only->check_release_source(*pin,window),std::runtime_error);
        EXPECT_NO_THROW(publisher->check_activation_source(*activation,window,writer::release_journal_work(window)));
        bytes[80]^=1;
        file_test::put(head,bytes);
        EXPECT_THROW(read_only->check_release_source(*pin,window),std::runtime_error);
        pin.reset();
        read_only.reset();
        {
            const auto reopened=open_read_only();
            const auto fresh_pin=reopened->pin_release_source(window);
            EXPECT_NO_THROW(reopened->check_release_source(*fresh_pin,window));
        }
        rolling = std::make_shared<health_window::Publisher>(health_window::Publisher::StorageOnlyLab::explicit_fixture,
            directory.get(), lease.get(), std::make_unique<health_window::Store>(window_root.path, installed, operation()),
            installed, ::geteuid(), ::getegid());
        const HealthFixture next(fixture, current, 3, 5);
        ASSERT_TRUE(admit(next));
        rolling.reset();
        EXPECT_THROW(verify(open_read_only()), std::exception);
        EXPECT_THROW(verify(publisher), std::exception);
        EXPECT_EQ(publisher->logical_records(), activation_records);
    }
}
TEST_F(RaucFixedHealthSlots, NextInstallUsesTheCommittedRollingPredecessorAfterReopen){
    activate_fixed();
    const auto initially_installed=fixture.installed;
    const auto original_scope=request.scope;
    const auto activation_records=publisher->logical_records();
    file_test::TempRoot rolling_root;
    file_test::files(rolling_root.path).reset();
    sbk::edge::boot_effect_lab::Clock clock;
    const auto operation=[&]{return sbk::edge::boot_effect_lab::window(clock);};
    auto storage=health_window::Store::create(rolling_root.path,initially_installed,operation());
    (void)storage->publish({},health_window::Publisher::initial(activation_records,initially_installed),operation());
    auto rolling=std::make_shared<health_window::Publisher>(health_window::Publisher::StorageOnlyLab::explicit_fixture,
        directory.get(),lease.get(),std::move(storage),initially_installed,::geteuid(),::getegid());
    HealthFixture first(fixture,Slot::b,2,5),second(fixture,Slot::b,3,5);
    auto next_boot=slots::variables(first.sector);next_boot.at("BOOT_B_LEFT")="2";
    rebase_health(second,next_boot);
    const auto close_boot=[&](const std::shared_ptr<health_window::Publisher>& writer,std::uint32_t generation,const HealthFixture& sample){
        const auto [name,bytes]=admission(sample);
        EXPECT_TRUE(writer->publish(name,bytes,{},{}));
        const plan_store::Journal plans(directory.get(),lease.get(),::geteuid(),::getegid(),{},journal::FallbackPolicy::supported,writer.get());
        const auto intent=install::Json::parse(sample.health_intent);
        (void)plans.publish_intent(intent);
        (void)plans.prepare_native(intent,nor::health_preimage_stamp(sample.before_sector,{sample.running}),sample.nor,sample.running);
        (void)plans.publish_receipt(install::Json::parse(health_plan::expected_receipt(sample.health_intent)));
        const journal::Journal owner(directory.get(),lease.get(),journal::DisarmPolicy::required,::geteuid(),::getegid(),{},
            journal::FallbackPolicy::supported,writer);
        return owner.record_good(generation,sample.boot,sample.running,sample.operation,sample.nor).bytes;
    };
    (void)close_boot(rolling,1,first);
    const auto last_good=close_boot(rolling,1,second);
    const auto committed_head=file_test::get(rolling_root.path/std::string(health_store::active));
    rolling.reset();publisher.reset();session.reset();
    auto successor=original_scope;
    successor.reservation_id=std::string(32,'5');
    successor.generation=2;
    successor.job_id=successor.installation_operation=std::string(32,'3');
    successor.source_slot="B";successor.target_slot="A";
    const mapped::Retained::HealthRoots retained_roots{{original_scope.reservation_id,rolling_root.path}};
    const auto reopen_history=[&](const mapped::Retained::HealthRoots& roots){
        return mapped::Retained::open(*store,successor.reservation_id,directory.get(),lease.get(),{},::geteuid(),::getegid(),{},roots,
            mapped::Retained::Capture::retirement_history);
    };
    EXPECT_THROW(reopen_history({}),std::exception);
    auto prefix=reopen_history(retained_roots);
    ASSERT_TRUE(prefix);
    const auto preflight=inventory::capture(directory.get(),lease.get(),{},::geteuid(),::getegid(),inventory::FormatSet::fallback_install,prefix.get());
    EXPECT_EQ(preflight.latest_generation,1U);
    EXPECT_TRUE(preflight.health_checkpoint_sha256);
    EXPECT_FALSE(prefix->logical_records().contains("last-good-1-1.json"));
    EXPECT_TRUE(prefix->logical_records().contains("last-good-1-2.json"));
    const auto& retirement_history=prefix->retirement_history(operation());
    ASSERT_TRUE(retirement_history && retirement_history->rolling.contains(1));
    EXPECT_EQ(retirement_history->rolling.at(1)->frontier(operation()).last_good_bytes(),last_good);
    EXPECT_EQ(retirement_history->records,prefix->logical_records());
    EXPECT_EQ(file_test::get(rolling_root.path/std::string(health_store::active)),committed_head);

    auto planned=intent_for(Slot::b);
    planned.generation=2;planned.job=successor.job_id;planned.boot=second.boot;
    planned.source_sha256=initially_installed.candidate_sha256;planned.target_before_sha256=initially_installed.source_sha256;
    planned.candidate_sha256=digest('f');planned.inventory_sha256=preflight.sha256;
    auto disabled=slots::variables(second.sector);disabled.at("BOOT_A_LEFT")="0";
    planned.nor_before=nor::stamp(seal_state(disabled),{Slot::b});
    request=mapped::Publisher::request(successor,13,profile);
    file_test::TempRoot newer_root;
    std::string newer_last_good;
    {
        const auto opened=store->create(request);
        ASSERT_TRUE(opened.ok());session=opened.session;
        publisher=std::make_shared<mapped::Publisher>(session,directory.get(),lease.get(),planned,true,::geteuid(),::getegid(),profile,prefix);
        const auto owner=mapped_owner();
        const auto previous_nor=nor::stamp(second.sector,{Slot::b});
        const auto wrong=disarm::bind(planned,std::string(32,'9'),digest('e'),previous_nor);
        EXPECT_THROW(owner.prepare_disarm(wrong,previous_nor),std::exception);
        const auto right=disarm::bind(planned,std::string(32,'9'),install::record::sha(last_good),previous_nor);
        EXPECT_EQ(owner.prepare_disarm(right,previous_nor),journal::DisarmBegin::write_required);
        EXPECT_EQ(owner.complete_disarm(2,planned.boot,planned.source,planned.nor_before,true,false).outcome,disarm::DisarmReadback::disabled);
        EXPECT_EQ(owner.prepare(planned,observe(planned,planned.target_before_sha256)),journal::Begin::published);
        const auto receipt=owner.complete(2,observe(planned,planned.candidate_sha256),true,false);
        ASSERT_EQ(receipt.outcome,Readback::installed);
        const auto after=owner.snapshot();
        ASSERT_TRUE(after.previous_good);
        EXPECT_EQ(after.previous_good->bytes,last_good);
        EXPECT_EQ(after.latest->intent,planned);

        ActivationFixture newer(Slot::b,2);
        newer.installed=planned;
        newer.installed_receipt=receipt;
        newer.before=seal_state(disabled);
        newer.after=seal_state(activation_guard::expected_state(planned,std::string(32,'b'),disabled));
        newer.intent=activation::bind(install::encode_intent(planned),install::encode_receipt(receipt),
            std::string(32,'b'),nor::activation_stamp(newer.after,{Slot::b}));
        newer.intent.version=2;
        ASSERT_EQ(owner.prepare_activation(newer.intent,newer.intent.before),journal::Begin::published);
        auto capacity=owner.open_mapped_dispatch(2);
        ASSERT_EQ(owner.prepare_activation_dispatch(2,capacity.get()),journal::Begin::published);
        ASSERT_EQ(owner.complete_activation(2,planned.boot,Slot::b,newer.intent.after,true,false,capacity.get()).outcome,
            activation::Readback::activated);
        const auto installed_source=publisher->pin_activation_source(operation(),{});
        EXPECT_EQ(installed_source->records(),publisher->logical_records());
        EXPECT_NO_THROW(publisher->check_activation_source(*installed_source,operation(),{}));
        file_test::files(newer_root.path).reset();
        auto newer_store=health_window::Store::create(newer_root.path,planned,operation());
        (void)newer_store->publish({},health_window::Publisher::initial(publisher->logical_records(),planned),operation());
        const auto newer_writer=std::make_shared<health_window::Publisher>(health_window::Publisher::StorageOnlyLab::explicit_fixture,
            directory.get(),lease.get(),std::move(newer_store),planned,::geteuid(),::getegid());
        newer_last_good=close_boot(newer_writer,2,HealthFixture(newer,Slot::a,4,5));
        const auto selected=rolling_root.path/std::string(health_store::active);
        {
            std::fstream file(selected,std::ios::in|std::ios::out|std::ios::binary);
            ASSERT_TRUE(file.put('X'));
        }
        EXPECT_THROW(publisher->check_activation_source(*installed_source,operation(),{}),std::runtime_error);
        {
            std::fstream file(selected,std::ios::in|std::ios::out|std::ios::binary);
            ASSERT_TRUE(file.put(committed_head.front()));
        }
        EXPECT_THROW(publisher->check_activation_source(*installed_source,operation(),{}),std::runtime_error);
    }
    publisher.reset();session.reset();prefix.reset();
    auto both=retained_roots;
    both.emplace(successor.reservation_id,newer_root.path);
    const auto reopen_both=[&]{
        return mapped::Retained::open(*store,std::string(32,'6'),directory.get(),lease.get(),{},::geteuid(),::getegid(),{},
            both,mapped::Retained::Capture::retirement_history);
    };
    auto current=reopen_both();
    ASSERT_TRUE(current);
    ASSERT_TRUE(current->committed_health_checkpoint());
    EXPECT_EQ(current->committed_health_checkpoint()->boundary.state().latest_good->bytes,newer_last_good);
    EXPECT_FALSE(current->logical_records().contains("last-good-1-2.json"));
    const auto& archived=current->retirement_history(operation());
    ASSERT_TRUE(archived && archived->rolling.size()==2);
    EXPECT_EQ(archived->rolling.at(1)->frontier(operation()).last_good_bytes(),last_good);
    EXPECT_EQ(archived->rolling.at(2)->frontier(operation()).last_good_bytes(),newer_last_good);
    EXPECT_TRUE(archived->records.contains("last-good-1-2.json"));
    EXPECT_EQ(file_test::get(rolling_root.path/std::string(health_store::active)),committed_head);

    using sbk::edge::rauc_config_retention::RollingSuffixReopenPin;
    auto previous_heads=archived->rolling;
    EXPECT_THROW((void)RollingSuffixReopenPin(rolling_root.path,previous_heads.at(1),operation(),::geteuid()),std::runtime_error);
    current.reset();
    EXPECT_THROW(reopen_both(),std::runtime_error);
    const RollingSuffixReopenPin first_pin(rolling_root.path,previous_heads.at(1),operation(),::geteuid());
    const RollingSuffixReopenPin second_pin(newer_root.path,previous_heads.at(2),operation(),::geteuid());
    EXPECT_FALSE(previous_heads.at(1));
    EXPECT_FALSE(previous_heads.at(2));
    const auto reopened=reopen_both();
    const auto& reopened_heads=reopened->retirement_history(operation())->rolling;
    EXPECT_NO_THROW(first_pin.verify(*reopened_heads.at(1),operation()));
    EXPECT_NO_THROW(second_pin.verify(*reopened_heads.at(2),operation()));
    std::stop_source stop;
    stop.request_stop();
    const auto live=operation();
    const sbk::edge::update::UpdateWindow stopped{clock,live.issued,live.deadline_ms,live.suspend_ms,stop.get_token()};
    EXPECT_THROW(second_pin.verify(*reopened_heads.at(2),stopped),std::runtime_error);

    const auto active=rolling_root.path/std::string(health_store::active);
    std::filesystem::rename(active,rolling_root.path/"displaced-head.bin");
    file_test::put(active,committed_head);
    EXPECT_THROW(first_pin.verify(*reopened_heads.at(1),operation()),std::runtime_error);
}
TEST_F(RaucFixedHealthSlots, ForegroundActivationSourceRecapturesReservedExtentsAndFencesAfterChange) {
    record_faults=std::make_shared<file_test::FaultControl>();
    record_faults->forward_record_operations=true;
    activate_fixed();
    sbk::edge::boot_effect_lab::Clock clock;
    const auto window=sbk::edge::boot_effect_lab::window(clock);
    const auto pinned=publisher->pin_activation_source(window,{});
    EXPECT_EQ(pinned->records(),publisher->logical_records());
    unsigned captures{};
    record_faults->observe=[&](auto method,auto,bool after) { if(method=="verify_unused_records"&&!after){++captures;} };
    EXPECT_NO_THROW(publisher->check_activation_source(*pinned,window,{}));
    EXPECT_EQ(captures,1U);
    const auto competing=mapped::Publisher::open_installed(session,directory.get(),lease.get(),{},::geteuid(),::getegid());
    EXPECT_THROW(competing->check_activation_source(*pinned,window,{}),std::runtime_error);
    const auto stopped=publisher->pin_activation_source(window,{});
    std::stop_source cancel;
    cancel.request_stop();
    const sbk::edge::update::UpdateWindow closed{clock,window.issued,window.deadline_ms,window.suspend_ms,cancel.get_token()};
    EXPECT_THROW(publisher->check_activation_source(*stopped,closed,{}),std::runtime_error);
    EXPECT_THROW(publisher->check_activation_source(*stopped,window,{}),std::runtime_error);
    const auto expired=publisher->pin_activation_source(window,{});
    EXPECT_THROW(publisher->check_activation_source(*expired,window,{std::chrono::steady_clock::now(),{},nullptr,nullptr}),std::runtime_error);
    ASSERT_TRUE(admit(HealthFixture(fixture,Slot::b,2,5)));
    EXPECT_THROW(publisher->check_activation_source(*pinned,window,{}),std::runtime_error);
    EXPECT_NE(pinned->records(),publisher->logical_records());
}

TEST_F(RaucFixedHealthSlots, ForegroundActivationSourceRejectsLossOfReservedExtent) {
    activate_fixed();
    sbk::edge::boot_effect_lab::Clock clock;
    const auto window=sbk::edge::boot_effect_lab::window(clock);
    const auto pinned=publisher->pin_activation_source(window,{});
    const auto fast=publisher->pin_activation_source(window,{},true);
    EXPECT_EQ(fast->records(),pinned->records());
    EXPECT_NO_THROW(publisher->check_activation_source(*fast,window,{}));
    const auto file=resource_file("journal-health1-receipt");
    ASSERT_GE(file.get(),0);
    ASSERT_EQ(::fallocate(file.get(),FALLOC_FL_PUNCH_HOLE|FALLOC_FL_KEEP_SIZE,0,4096),0);
    EXPECT_THROW(publisher->check_activation_source(*fast,window,{}),std::runtime_error);
    EXPECT_FALSE(session->valid());
}
TEST_F(RaucFixedHealthSlots, HealthPreparationUsesBoundedFreshCapturesAndRejectsLaterChanges){
    record_faults=std::make_shared<file_test::FaultControl>(); record_faults->forward_record_operations=true;
    activate_fixed();
    const HealthFixture health(fixture,Slot::b,2,5);
    ASSERT_TRUE(admit(health));
    const auto plans=mapped_plans();
    unsigned captures{};
    record_faults->observe=[&](auto method,auto,bool after){if(method=="verify_unused_records"&&!after){++captures;}};
    const auto intent=install::Json::parse(health.health_intent);
    ASSERT_EQ(plans.publish_intent(intent),journal::Begin::published);
    EXPECT_LE(captures,3U);
    captures=0;
    ASSERT_EQ(plans.prepare_native(intent,nor::health_preimage_stamp(health.before_sector,{health.running}),
        health.nor,health.running),journal::Begin::published);
    EXPECT_LE(captures,4U); // Read view, one fresh capacity capture and concrete pre/post publication.
    record_faults->observe={};
    auto changed=intent; changed["context"]["native_admission_sha256"]=digest('f');
    EXPECT_THROW(plans.publish_intent(changed),std::runtime_error);
    EXPECT_EQ(plans.intent_bytes(health.operation),health.health_intent);
    (void)confirm(health);
    EXPECT_THROW(plans.publish_intent(intent),std::runtime_error);
}
TEST_F(RaucFixedHealthSlots, GrantCapacityRequiresDurableIntentAndDenialCannotBindAnOperation){
    activate_fixed();
    const HealthFixture health(fixture,Slot::b,2,5);
    ASSERT_TRUE(admit(health));
    const auto admitted=publisher->logical_records();
    EXPECT_THROW(publisher->check_health_completion_capacity(health.operation),std::runtime_error);
    EXPECT_EQ(publisher->logical_records(),admitted);
    const auto intent=install::Json::parse(health.health_intent);
    ASSERT_EQ(mapped_plans().publish_intent(intent),journal::Begin::published);
    ASSERT_EQ(mapped_plans().prepare_native(intent,nor::health_preimage_stamp(health.before_sector,{health.running}),
        health.nor,health.running),journal::Begin::published);
    EXPECT_NO_THROW(publisher->check_health_completion_capacity(health.operation));
    const auto prepared=publisher->logical_records();
    EXPECT_THROW(publisher->check_health_completion_capacity(std::string(32,'f')),std::runtime_error);
    EXPECT_EQ(publisher->logical_records(),prepared);
    (void)confirm(health);
    EXPECT_THROW(publisher->check_health_completion_capacity(health.operation),std::runtime_error);
}
TEST_F(RaucFixedHealthSlots, AdmissionConsumesOneBootEvenWithoutIntentAndStopsAtTheFixedLimit){
    activate_fixed();
    for(unsigned char boot=2;boot<6;++boot){ASSERT_TRUE(admit(HealthFixture(fixture,Slot::b,boot,5)));}
    restart();
    EXPECT_FALSE(admit(HealthFixture(fixture,Slot::b,4,5)));
    EXPECT_THROW(admit(HealthFixture(fixture,Slot::b,6,5)),std::runtime_error);
    EXPECT_EQ(session->read("journal-health3-intent").state,sbk::edge::update::RootJobRecordState::unused_bytes);
    EXPECT_EQ(std::distance(std::filesystem::directory_iterator(root),std::filesystem::directory_iterator{}),1);
}
TEST_F(RaucFixedHealthSlots, FourCompletedHealthBootsStillPreserveTheLegacyAdmissionLimit){
    activate_fixed();
    std::array<ino_t,sbk::edge::rauc_fixed_health_slots::slots> inodes{};
    for(std::size_t i=0;i<inodes.size();++i){
        inodes[i]=DispatchRoot::info(resource_path(sbk::edge::rauc_fixed_health_slots::key(i))).st_ino;
    }
    std::string sector,previous;
    for(unsigned char seed=2;seed<6;++seed){
        HealthFixture health(fixture,Slot::b,seed,5);
        if(!sector.empty()){
            auto state=slots::variables(sector);state.at("BOOT_B_LEFT")="2";
            rebase_health(health,state);
        }
        ASSERT_TRUE(admit(health));
        const auto proof=confirm(health);
        EXPECT_EQ(proof.value.revision,seed-1U);
        EXPECT_EQ(proof.value.previous_sha256,previous);
        previous=install::record::sha(proof.bytes);sector=health.sector;
        restart(true);
        ASSERT_TRUE(mapped_owner().latest_good());
        EXPECT_EQ(mapped_owner().latest_good()->bytes,proof.bytes);
    }
    const auto before=publisher->logical_records();
    const auto good_before=mapped_owner().latest_good()->bytes;
    const auto candidate=health_checkpoint::capture_initial_candidate(directory.get(),lease.get(),fixture.installed,
        *publisher,::geteuid(),::getegid());
    const auto frontier=read_health_checkpoint(candidate,fixture.installed);
    EXPECT_EQ(frontier.last_good_bytes(),good_before);
    EXPECT_EQ(frontier.frontier().revision,4U);
    EXPECT_EQ(frontier.payload().witnesses.size(),11U);
    HealthFixture fifth(fixture,Slot::b,6,5);
    auto state=slots::variables(sector);state.at("BOOT_B_LEFT")="2";rebase_health(fifth,state);
    auto prefix=inventory::capture_files(directory.get(),lease.get(),::geteuid(),::getegid());
    for(const auto& row:before){ASSERT_TRUE(prefix.insert(row).second);}
    auto pending=prefix;
    const auto [admission_name,admission_bytes]=admission(fifth);pending.emplace(admission_name,admission_bytes);
    EXPECT_THROW(health_checkpoint::initial_candidate(pending,fixture.installed),std::exception);
    auto incomplete=prefix;incomplete.erase("healthy-"+frontier.frontier().operation+"-receipt.json");
    EXPECT_THROW(health_checkpoint::initial_candidate(incomplete,fixture.installed),std::exception);
    auto mixed=prefix;
    const auto old_admission="health-admission-02000000000000000000000000000000.json";
    auto changed=install::Json::parse(mixed.at(old_admission));changed["native_sha256"]=digest('f');
    mixed.at(old_admission)=changed.dump();
    EXPECT_THROW(health_checkpoint::initial_candidate(mixed,fixture.installed),std::exception);
    mixed=prefix;mixed.erase(old_admission);
    EXPECT_THROW(health_checkpoint::initial_candidate(mixed,fixture.installed),std::exception);
    EXPECT_THROW(admit(fifth),std::runtime_error);
    restart(true);
    EXPECT_EQ(publisher->logical_records(),before);
    EXPECT_EQ(mapped_owner().latest_good()->bytes,good_before);
    for(std::size_t i=0;i<inodes.size();++i){
        EXPECT_EQ(DispatchRoot::info(resource_path(sbk::edge::rauc_fixed_health_slots::key(i))).st_ino,inodes[i]);
    }
    EXPECT_EQ(std::distance(std::filesystem::directory_iterator(root),std::filesystem::directory_iterator{}),1);
}
TEST_F(RaucFixedHealthSlots, LostHeadroomBlocksNewWorkButRecoveryUsesOriginalTerminalSlots){
    record_faults=std::make_shared<file_test::FaultControl>();
    record_faults->forward_record_operations=true;
    activate_fixed();
    const HealthFixture health(fixture,Slot::b,2,5),next(fixture,Slot::b,3,5);
    const auto intent=install::Json::parse(health.health_intent);
    const auto receipt_inode=DispatchRoot::info(resource_path("journal-health0-receipt")).st_ino;
    ASSERT_TRUE(admit(health));
    ASSERT_EQ(mapped_plans().publish_intent(intent),journal::Begin::published);
    ASSERT_EQ(mapped_plans().prepare_native(intent,nor::health_preimage_stamp(health.before_sector,{health.running}),
        health.nor,health.running),journal::Begin::published);
    record_faults->fault=[](auto method,auto,bool after)->std::optional<sbk::edge::platform::FileError>{
        if(method=="space"&&!after){return sbk::edge::platform::FileError::no_space;}
        return {};
    };
    EXPECT_THROW(publisher->check_health_completion_capacity(health.operation),std::runtime_error);
    restart();
    EXPECT_FALSE(admit(health));
    EXPECT_THROW(admit(next),std::runtime_error);
    restart();
    EXPECT_EQ(mapped_plans().recover(health.operation,planned_observation(health,health.sector,health.boot),true).at("phase"),"confirmed");
    EXPECT_TRUE(mapped_plans().receipt(health.operation));
    EXPECT_TRUE(mapped_owner().latest_good());
    EXPECT_EQ(DispatchRoot::info(resource_path("journal-health0-receipt")).st_ino,receipt_inode);
    EXPECT_EQ(std::distance(std::filesystem::directory_iterator(root),std::filesystem::directory_iterator{}),1);
}
TEST_F(RaucFixedHealthSlots, IntentRequiresTheSameBootAdmissionAndExactProof){
    activate_fixed();
    const HealthFixture health(fixture,Slot::b,2,5),other(fixture,Slot::b,3,5);
    const auto intent=install::Json::parse(health.health_intent);
    ASSERT_TRUE(admit(other));
    EXPECT_THROW(mapped_plans().publish_intent(intent),std::runtime_error);
    ASSERT_TRUE(admit(health));
    auto changed=intent;
    changed["context"]["native_admission_sha256"]=digest('f');
    EXPECT_THROW(mapped_plans().publish_intent(changed),std::runtime_error);
    EXPECT_EQ(mapped_plans().publish_intent(intent),journal::Begin::published);
}
TEST_F(RaucFixedHealthSlots, LostUnusedExtentInvalidatesEvenAnInventoryRead){
    activate_fixed();
    const HealthFixture health(fixture,Slot::b,2,5);
    ASSERT_TRUE(admit(health));
    (void)confirm(health);
    const auto before=publisher->logical_records();
    ASSERT_EQ(publisher->logical_records(),before); // Warm a decode containing a completed prior boot.
    const auto file=resource_file("journal-health1-receipt");
    ASSERT_GE(file.get(),0);
    ASSERT_EQ(::fallocate(file.get(),FALLOC_FL_PUNCH_HOLE|FALLOC_FL_KEEP_SIZE,0,4096),0);
    EXPECT_THROW(publisher->logical_records(),std::runtime_error);
    EXPECT_FALSE(session->valid());
}
TEST_F(RaucFixedHealthSlots, ChangedPhysicalHealthBytesCannotReuseThePriorBootDecode){
    activate_fixed();
    const HealthFixture health(fixture,Slot::b,2,5);
    ASSERT_TRUE(admit(health));
    (void)confirm(health);
    const auto before=publisher->logical_records();
    ASSERT_EQ(publisher->logical_records(),before);
    // The outer record is valid and durable; the newly occupied health cell
    // is semantically invalid. A previous valid decode must not hide it.
    ASSERT_TRUE(session->put("journal-health1-admission","{}").ok());
    EXPECT_THROW(publisher->logical_records(),std::runtime_error);
    EXPECT_THROW(publisher->logical_records(),std::runtime_error);
}
TEST_F(RaucFixedHealthSlots, DuplicatePhysicalNameIsDeniedOnRead){
    activate_fixed();
    const HealthFixture health(fixture,Slot::b,2,5);
    const auto [name,bytes]=admission(health);
    ASSERT_TRUE(admit(health));
    put(name,bytes);
    EXPECT_THROW(publisher->logical_records(),std::runtime_error);
}
TEST_F(RaucFixedHealthSlots, WarmInventoryValidationCannotRestoreARevokedNamedNamespaceLease){
    activate_fixed();
    const HealthFixture health(fixture,Slot::b,2,5);
    ASSERT_TRUE(admit(health));
    (void)confirm(health);
    const auto before=publisher->logical_records();
    ASSERT_EQ(publisher->logical_records(),before);
    const auto leaf="health-plan-"+std::string(32,'f')+".json";
    put(leaf,"{}"); // Protected file, invalid cross-record inventory after a cached complete boot.
    EXPECT_THROW(publisher->logical_records(),std::runtime_error);
    EXPECT_THROW(publisher->logical_records(),std::runtime_error);
    ASSERT_TRUE(std::filesystem::remove(root/leaf));
    EXPECT_THROW(publisher->logical_records(),std::runtime_error);
}
TEST_F(RaucFixedHealthSlots, WarmInventoryValidationRejectsAPlanWithADifferentPreviousProof){
    activate_fixed();
    const HealthFixture first(fixture,Slot::b,2,5);
    ASSERT_TRUE(admit(first));
    const auto good=confirm(first);
    HealthFixture next(fixture,Slot::b,3,5);
    auto state=slots::variables(first.sector);state["BOOT_B_LEFT"]="2";rebase_health(next,state);
    ASSERT_TRUE(admit(next));
    ASSERT_EQ(mapped_plans().publish_intent(install::Json::parse(next.health_intent)),journal::Begin::published);
    const auto before=publisher->logical_records();
    ASSERT_EQ(publisher->logical_records(),before);
    const auto changed=health_plan::make(next.evidence(),next.running,
        nor::health_preimage_stamp(next.before_sector,{next.running}),next.nor,2,digest('f'));
    ASSERT_NE(changed.expected.previous_sha256,install::record::sha(good.bytes));
    const auto bytes=health_plan::encode(changed);
    ASSERT_TRUE(health_plan::decode(bytes));
    ASSERT_TRUE(session->put("journal-health1-plan",bytes).ok());
    // Outer envelope and the plan codec are valid; full history binding is not.
    EXPECT_THROW(publisher->logical_records(),std::runtime_error);
    EXPECT_THROW(publisher->logical_records(),std::runtime_error);
}
TEST_F(RaucFixedHealthSlots, ShortGenericPoolRejectsDisarmBeforePublishingAnIntent){
    make(12,true,mapped::Publisher::Profile::fixed_health);
    const auto intent=disarm::bind(fixture.installed,std::string(32,'c'),digest('e'),fixture.installed.nor_before);
    EXPECT_THROW(mapped_owner().prepare_disarm(intent,intent.before),std::runtime_error);
    EXPECT_FALSE(mapped_owner().snapshot().latest_disarm);
}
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
TEST_F(RaucMappedDispatch, PendingDispatchReadbackIsBoundAndCannotReopenConsumedAuthority){
    begin();auto capacity=mapped_owner().open_mapped_dispatch(1);
    EXPECT_THROW(mapped_owner().check_pending_activation_dispatch(*capacity),std::runtime_error);
    ASSERT_EQ(mapped_owner().prepare_activation_dispatch(1,capacity.get()),journal::Begin::published);
    const auto before=file_test::get(resource_path("journal-dispatch-marker"));
    EXPECT_NO_THROW(mapped_owner().check_pending_activation_dispatch(*capacity));
    EXPECT_NO_THROW(mapped_owner().check_pending_activation_dispatch(*capacity));
    sbk::edge::rauc_record_publication::Work expired;
    expired.deadline=std::chrono::steady_clock::now()-std::chrono::seconds(1);
    EXPECT_THROW(mapped_owner().check_pending_activation_dispatch(*capacity,expired),std::runtime_error);
    EXPECT_EQ(file_test::get(resource_path("journal-dispatch-marker")),before);
    EXPECT_EQ(complete(*capacity).outcome,activation::Readback::activated);
    EXPECT_THROW(mapped_owner().check_pending_activation_dispatch(*capacity),std::runtime_error);
}
TEST_F(RaucMappedDispatch, PendingDispatchRejectsAnotherPublisherEvenOnTheSameRecordSession){
    begin();auto capacity=mapped_owner().open_mapped_dispatch(1);
    ASSERT_EQ(mapped_owner().prepare_activation_dispatch(1,capacity.get()),journal::Begin::published);
    auto other=std::make_shared<mapped::Publisher>(session,directory.get(),lease.get(),fixture.installed,false,
        ::geteuid(),::getegid(),profile);
    const journal::Journal foreign(directory.get(),lease.get(),journal::DisarmPolicy::required,
        ::geteuid(),::getegid(),{},journal::FallbackPolicy::supported,other);
    EXPECT_THROW(foreign.check_pending_activation_dispatch(*capacity),std::runtime_error);
    EXPECT_NO_THROW(mapped_owner().check_pending_activation_dispatch(*capacity));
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
