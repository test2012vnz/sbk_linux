#include "boot_effect_record.hpp"
#include "rauc_confirmation_scope.hpp"
#include <gtest/gtest.h>
#include <grp.h>
#include <sys/prctl.h>

namespace {
namespace record = sbk::edge::boot_effect_record;
namespace channel = sbk::edge::update::development;
using namespace sbk::edge::update;
using Json = nlohmann::json;
template<class Bytes> std::string hex_bytes(const Bytes& bytes) {
    constexpr char digits[] = "0123456789abcdef"; std::string out;
    for (auto b : bytes) { out += digits[b >> 4U]; out += digits[b & 15U]; } return out;
}
Json context(const std::string& slot) {
    const TrialBinding binding{{1}, {2}, {3}, {4}, {5}, {6}, 1, slot};
    const channel::ConfirmationRequest request{{7}, {2}, 1, channel::ConfirmationMethod::confirm, {1000, 1001}, 1500, 5, binding, {8}};
    const BackendObservation observed{binding, {}, {500, 501}, {2}, {}, 500, 3, BackendPhase::trial, true, false};
    const channel::ConfirmationResponse admission{{9}, 1, channel::ConfirmationMethod::inspect, observed, {}};
    return {{"request", channel::encode_confirmation_request(request)}, {"admission", channel::encode_confirmation_response(admission)},
        {"native_admission_sha256", std::string(64, 'a')}, {"requester", {{"pid", 100}, {"birth", 200}, {"uid", 21005}, {"gid", 21005}}},
        {"health_reporter", std::string(32, 'b')}, {"health_graph", std::string(64, 'c')}, {"health_sequence", 5},
        {"health_sampled_ms", 900}, {"health_valid_until_ms", 1800}};
}
Json scoped_record(record::Kind kind, const std::string& slot = "B") {
    Json value{{"format", kind == record::Kind::intent ? "sbk.edge.nor-guard-lab-intent" : "sbk.edge.nor-guard-lab-receipt"},
        {"version", 4}, {"action", "rauc-healthy-" + slot}, {"operation", hex_bytes(Identity{8})}, {"boot", "02000000-0000-0000-0000-000000000000"},
        {"after", std::string(64, 'd')}, {"context", context(slot)}};
    if (kind == record::Kind::intent) {
        value.update(Json{{"before", std::string(64, 'e')}, {"issued_monotonic_ms", 1000}, {"issued_boottime_ms", 1001}, {"deadline_ms", 1500}, {"production_admission", false}});
    } else {
        value.update(Json{{"resolved_by_readback", true}, {"child_quiesced", true}, {"completion_ack_used", false},
            {"effect_dispatches", 1}, {"observed_exit", 0}, {"reconciled", false}, {"install_authority", false}});
    }
    return value;
}
TEST(RaucConfirmationScope, V4RecordsPreserveFullMainBindingAndOriginalWindowForBothSlots) {
    for (const auto* slot : {"A", "B"}) {
        const auto intent = scoped_record(record::Kind::intent, slot), receipt = scoped_record(record::Kind::receipt, slot);
        ASSERT_TRUE(record::parse(intent.dump(), record::Kind::intent)); ASSERT_TRUE(record::parse(receipt.dump(), record::Kind::receipt));
        EXPECT_TRUE(record::same_operation(intent, receipt)); EXPECT_LE(intent.dump().size(), 4096U);
        auto recovered = receipt; recovered["reconciled"] = true; recovered["observed_exit"] = nullptr;
        EXPECT_TRUE(record::parse(recovered.dump(), record::Kind::receipt)); EXPECT_TRUE(record::same_operation(intent, recovered));
    }
}
TEST(RaucConfirmationScope, OldRecordVersionsCannotAcquireConfirmationContext) {
    for (int version : {2, 3}) {
        auto value = scoped_record(record::Kind::intent); value["version"] = version;
        EXPECT_FALSE(record::parse(value.dump(), record::Kind::intent));
    }
    auto value = scoped_record(record::Kind::intent); value.erase("context"); EXPECT_FALSE(record::parse(value.dump(), record::Kind::intent));
    value = scoped_record(record::Kind::intent); value["action"] = "rauc-confirm-B"; EXPECT_FALSE(record::parse(value.dump(), record::Kind::intent));
}
TEST(RaucConfirmationScope, CannotRenewIssuedTimeOrWidenTheMainOrHealthDeadline) {
    for (const auto* field : {"issued_monotonic_ms", "issued_boottime_ms"}) {
        auto value = scoped_record(record::Kind::intent); value[field] = 1002; EXPECT_FALSE(record::parse(value.dump(), record::Kind::intent));
    }
    auto value = scoped_record(record::Kind::intent); value["deadline_ms"] = 1501; EXPECT_FALSE(record::parse(value.dump(), record::Kind::intent));
    value = scoped_record(record::Kind::intent); value["context"]["health_valid_until_ms"] = 1499; EXPECT_FALSE(record::parse(value.dump(), record::Kind::intent));
    value["deadline_ms"] = 1400; EXPECT_TRUE(record::parse(value.dump(), record::Kind::intent));
    value = scoped_record(record::Kind::intent); value["context"]["health_sampled_ms"] = 1801; EXPECT_FALSE(record::parse(value.dump(), record::Kind::intent));
}
TEST(RaucConfirmationScope, RejectsRequesterPrivilegeMissingProofAndChangedAdmission) {
    for (const auto* field : {"uid", "gid", "birth"}) {
        auto value = scoped_record(record::Kind::intent); value["context"]["requester"][field] = 0; EXPECT_FALSE(record::parse(value.dump(), record::Kind::intent));
    }
    auto value = scoped_record(record::Kind::intent); value["context"]["health_graph"] = std::string(64, '0'); EXPECT_FALSE(record::parse(value.dump(), record::Kind::intent));
    value = scoped_record(record::Kind::intent); value["context"]["admitted"] = true; EXPECT_FALSE(record::parse(value.dump(), record::Kind::intent));
    value = scoped_record(record::Kind::intent); auto admission = channel::decode_confirmation_response(value["context"]["admission"].get<std::string>()).value();
    admission.observation->binding.config[0] ^= 1; value["context"]["admission"] = channel::encode_confirmation_response(admission);
    EXPECT_FALSE(record::parse(value.dump(), record::Kind::intent));
}
TEST(RaucConfirmationScope, EveryContextFieldIsPartOfReceiptIdentity) {
    auto intent = scoped_record(record::Kind::intent), receipt = scoped_record(record::Kind::receipt);
    receipt["context"]["health_sequence"] = 6; ASSERT_TRUE(record::parse(receipt.dump(), record::Kind::receipt));
    EXPECT_FALSE(record::same_operation(intent, receipt));
    receipt = scoped_record(record::Kind::receipt); receipt["context"]["requester"]["birth"] = 201;
    EXPECT_FALSE(record::same_operation(intent, receipt));
}
TEST(RaucConfirmationScope, HealthyCurrentSlotKeepsPendingOtherSlotAndBootOrderAcrossRepeatedBoots) {
    using sbk::edge::rauc_confirmation_lab::healthy_boot_state;
    for (const auto* current : {"A", "B"}) {
        sbk::edge::boot_effect_lab::Map state{{"BOOT_ORDER", "B A"}, {"BOOT_A_LEFT", "2"}, {"BOOT_B_LEFT", "1"}, {"UNRELATED", "same"}};
        const auto counter = std::string("BOOT_") + current + "_LEFT";
        const auto other = current == std::string("A") ? "BOOT_B_LEFT" : "BOOT_A_LEFT";
        const auto prior_other = state.at(other);
        for (unsigned boot = 0; boot < 6; ++boot) {
            state = healthy_boot_state(state, current); EXPECT_EQ(state.at(counter), "3");
            EXPECT_EQ(state.at(other), prior_other); EXPECT_EQ(state.at("BOOT_ORDER"), "B A"); EXPECT_EQ(state.at("UNRELATED"), "same");
            state[counter] = "2"; // U-Boot consumption before the next healthy job.
        }
    }
}
TEST(RaucConfirmationScope, VerifiedExhaustedFallbackPromotesCurrentAndKeepsEveryOtherValue) {
    using namespace sbk::edge::rauc_confirmation_lab;
    for (const auto* current : {"A", "B"}) {
        const auto* other = std::string_view(current) == "A" ? "B" : "A";
        const auto counter = std::string("BOOT_") + current + "_LEFT";
        const auto peer = std::string("BOOT_") + other + "_LEFT";
        Map before{{"BOOT_ORDER", std::string(other) + ' ' + current}, {counter, "2"}, {peer, "0"}, {"UNRELATED", "same"}};
        const auto after = healthy_boot_state(before, current, HealthBootOrder::promote_exhausted_fallback);
        EXPECT_EQ(after.at("BOOT_ORDER"), std::string(current) + ' ' + other);
        EXPECT_EQ(after.at(counter), "3"); EXPECT_EQ(after.at(peer), "0");
        EXPECT_EQ(after.at("UNRELATED"), "same"); EXPECT_EQ(before.at(counter), "2");
        EXPECT_EQ(healthy_boot_state(before, current).at("BOOT_ORDER"), before.at("BOOT_ORDER"));
    }
}
TEST(RaucConfirmationScope, FallbackPromotionRejectsAStillBootablePeerOrUnknownPolicy) {
    using namespace sbk::edge::rauc_confirmation_lab;
    for (const auto* current : {"A", "B"}) {
        const auto* other = std::string_view(current) == "A" ? "B" : "A";
        const auto counter = std::string("BOOT_") + current + "_LEFT";
        const auto peer = std::string("BOOT_") + other + "_LEFT";
        Map before{{"BOOT_ORDER", std::string(other) + ' ' + current}, {counter, "2"}, {peer, "0"}};
        for (const auto* attempts : {"1", "2", "3"}) {
            before[peer] = attempts;
            EXPECT_THROW(healthy_boot_state(before, current, HealthBootOrder::promote_exhausted_fallback), std::runtime_error);
            EXPECT_EQ(healthy_boot_state(before, current).at("BOOT_ORDER"), before.at("BOOT_ORDER"));
        }
        EXPECT_THROW(healthy_boot_state(before, current, static_cast<HealthBootOrder>(99)), std::runtime_error);
    }
}
TEST(RaucConfirmationScope, OriginalRequesterRequiresExactLivePidfdBirthAndUnprivilegedCredentials) {
    using namespace sbk::edge::boot_effect_lab;
    if (::geteuid() != 0) { GTEST_SKIP() << "Root kernel requester fixture"; }
    int ready[2]{}; ASSERT_EQ(::pipe2(ready, O_CLOEXEC), 0); Fd reader(ready[0]), writer(ready[1]); Child child;
    child.pid = ::fork(); ASSERT_GE(child.pid, 0);
    if (!child.pid) {
        reader.reset();
        if (::setgroups(0, nullptr) || ::setresgid(21005, 21005, 21005) || ::setresuid(21005, 21005, 21005) ||
            ::prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) || ::prctl(PR_SET_DUMPABLE, 1, 0, 0, 0)) { ::_exit(2); }
        ssize_t written{};
        do { written = ::write(writer.get(), "x", 1); } while (written < 0 && errno == EINTR);
        if (written != 1) { ::_exit(3); }
        writer.reset();
        for (;;) { (void)::pause(); }
    }
    writer.reset(); pollfd available{reader.get(), POLLIN, 0}; ASSERT_GT(::poll(&available, 1, 2000), 0);
    char marker{}; ASSERT_EQ(::read(reader.get(), &marker, 1), 1); ASSERT_EQ(marker, 'x');
    auto pidfd = high(static_cast<int>(::syscall(SYS_pidfd_open, child.pid, 0)));
    const auto birth = sbk::edge::platform::linux::parse_process_birth(read_file(("/proc/" + std::to_string(child.pid) + "/stat").c_str(), 4096)); ASSERT_TRUE(birth);
    Json identity{{"pid", child.pid}, {"birth", birth->start_ticks}, {"uid", 21005}, {"gid", 21005}};
    EXPECT_NO_THROW(sbk::edge::rauc_confirmation_lab::check_requester(pidfd.get(), identity));
    auto changed = identity; changed["birth"] = birth->start_ticks + 1;
    EXPECT_THROW(sbk::edge::rauc_confirmation_lab::check_requester(pidfd.get(), changed), std::exception);
    changed = identity; changed["uid"] = 21006; EXPECT_THROW(sbk::edge::rauc_confirmation_lab::check_requester(pidfd.get(), changed), std::exception);
    auto different = high(static_cast<int>(::syscall(SYS_pidfd_open, ::getpid(), 0)));
    EXPECT_THROW(sbk::edge::rauc_confirmation_lab::check_requester(different.get(), identity), std::exception);
    EXPECT_EQ(::kill(child.pid, SIGKILL), 0);
    int status{}; pid_t reaped{}; do { reaped = ::waitpid(child.pid, &status, 0); } while (reaped < 0 && errno == EINTR);
    ASSERT_EQ(reaped, child.pid); child.pid = -1; EXPECT_TRUE(WIFSIGNALED(status)); EXPECT_EQ(WTERMSIG(status), SIGKILL);
    EXPECT_THROW(sbk::edge::rauc_confirmation_lab::check_requester(pidfd.get(), identity), std::exception);
}
TEST(RaucConfirmationScope, V4CannotReachDeviceOrJournalWithoutNativeGrantCallback) {
    using namespace sbk::edge::boot_effect_lab;
    LabBinding binding; binding.journal_version = 4; binding.context = context("B");
    Clock clock; sbk::edge::platform::linux::NorBootPolicy policy;
    try { (void)exercise(-1, -1, clock, policy, "02000000-0000-0000-0000-000000000000", "lost-ack", &binding); FAIL() << "unscoped v4 accepted"; }
    catch (const std::runtime_error& error) { EXPECT_STREQ(error.what(), "native scoped grant required"); }
}
TEST(RaucConfirmationScope, V5CannotReachDeviceOrJournalWithoutBothDurablePlanHooks) {
    using namespace sbk::edge::boot_effect_lab;
    LabBinding binding; binding.journal_version=5; binding.context=context("B"); binding.cancellation=0;
    binding.before_grant=[](const sbk::edge::update::UpdateWindow&){};
    Clock clock; sbk::edge::platform::linux::NorBootPolicy policy;
    try { (void)exercise(-1,-1,clock,policy,"02000000-0000-0000-0000-000000000000","lost-ack",&binding); FAIL()<<"unplanned v5 accepted"; }
    catch(const std::runtime_error& error) { EXPECT_STREQ(error.what(),"planned health journal required"); }
}
}
