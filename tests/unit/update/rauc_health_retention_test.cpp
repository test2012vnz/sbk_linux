#include "rauc_health_retention.hpp"
#include "rauc_health_no_effect.hpp"
#include <gtest/gtest.h>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sys/file.h>

namespace {
namespace gc = sbk::edge::rauc_health_retention;
namespace record = sbk::edge::boot_effect_record;
namespace channel = sbk::edge::update::development;
using namespace sbk::edge::update;
using Json = nlohmann::json;
std::string hex(const auto& bytes) {
    constexpr char digits[] = "0123456789abcdef"; std::string out;
    for (auto b : bytes) { out += digits[b >> 4U]; out += digits[b & 15U]; } return out;
}
std::string uuid(unsigned char id) { const auto value = hex(Identity{id}); return value.substr(0,8)+'-'+value.substr(8,4)+'-'+value.substr(12,4)+'-'+value.substr(16,4)+'-'+value.substr(20); }
struct Records { std::string admission_name, intent_name, receipt_name; Json admission, intent, receipt; };
Records records(unsigned char boot, unsigned char op) {
    const TrialBinding binding{{boot,1}, {boot}, {3}, {4}, {5}, {6}, 1, "B"};
    const channel::ConfirmationRequest request{{7}, {boot}, 1, channel::ConfirmationMethod::confirm, {1000,1001}, 1500, 5, binding, {op}};
    const BackendObservation observed{binding, {}, {500,501}, {boot}, {}, 500, 3, BackendPhase::trial, true, false};
    const auto admitted = channel::encode_confirmation_response({{9}, 1, channel::ConfirmationMethod::inspect, observed, {}});
    const Json context{{"request", channel::encode_confirmation_request(request)}, {"admission", admitted},
        {"native_admission_sha256", std::string(64,'a')}, {"requester", {{"pid",100},{"birth",200},{"uid",21005},{"gid",21005}}},
        {"health_reporter",std::string(32,'b')}, {"health_graph",std::string(64,'c')}, {"health_sequence",5}, {"health_sampled_ms",900}, {"health_valid_until_ms",1800}};
    Records result; const auto prefix = "healthy-" + hex(Identity{op}) + '-';
    result.admission_name = "health-admission-" + hex(Identity{boot}) + ".json"; result.intent_name = prefix + "intent.json"; result.receipt_name = prefix + "receipt.json";
    result.admission = {{"format","sbk.edge.native-health-admission"},{"version",1},{"native_sha256",std::string(64,'a')},{"admission",admitted}};
    result.intent = {{"format","sbk.edge.nor-guard-lab-intent"},{"version",4},{"action","rauc-healthy-B"},{"operation",hex(Identity{op})},
        {"boot",uuid(boot)},{"before",std::string(64,'e')},{"after",std::string(64,'d')},{"issued_monotonic_ms",1000},
        {"issued_boottime_ms",1001},{"deadline_ms",1500},{"production_admission",false},{"context",context}};
    result.receipt = {{"format","sbk.edge.nor-guard-lab-receipt"},{"version",4},{"action","rauc-healthy-B"},{"operation",hex(Identity{op})},
        {"boot",uuid(boot)},{"after",std::string(64,'d')},{"context",context},{"resolved_by_readback",true},{"child_quiesced",true},
        {"completion_ack_used",false},{"effect_dispatches",1},{"observed_exit",0},{"reconciled",false},{"install_authority",false}};
    gc::need(record::parse(result.intent.dump(),record::Kind::intent).has_value() && record::parse(result.receipt.dump(),record::Kind::receipt).has_value());
    return result;
}
class Fixture {
public:
    Fixture() {
        std::array<char,64> pattern{}; const std::string value = "/tmp/sbk-health-retention-XXXXXX"; std::copy(value.begin(),value.end(),pattern.begin());
        const auto* path = ::mkdtemp(pattern.data()); gc::need(path != nullptr); root = path;
        dir = ::open(path,O_RDONLY|O_DIRECTORY|O_CLOEXEC); gc::need(dir >= 0);
        lease = ::openat(dir,"owner.lock",O_RDWR|O_CREAT|O_EXCL|O_CLOEXEC,0600); gc::need(lease >= 0 && !::flock(lease,LOCK_EX|LOCK_NB));
    }
    ~Fixture() { (void)::close(lease); (void)::close(dir); std::filesystem::remove_all(root); }
    void write(const std::string& name, const std::string& bytes) {
        std::ofstream file(root/name,std::ios::binary|std::ios::trunc); file << bytes; file.close(); gc::need(!file.fail() && !::chmod((root/name).c_str(),0600));
    }
    void add(unsigned char boot, unsigned char op, bool pending = false) {
        const auto value=records(boot,op); write(value.admission_name,value.admission.dump()); write(value.intent_name,value.intent.dump());
        if (!pending) { write(value.receipt_name,value.receipt.dump()); }
    }
    gc::Result collect(const gc::Pins& pins, gc::Cut cut = {}) { gc::Journal journal(dir,lease,::geteuid(),::getegid(),std::move(cut)); return journal.collect(pins); }
    bool has(const std::string& name) const { return std::filesystem::exists(root/name); }
    std::string read(const std::string& name) const { std::ifstream file(root/name); return {std::istreambuf_iterator<char>(file), {}}; }
    std::filesystem::path root; int dir{-1},lease{-1};
};
const gc::Pins pins{uuid(3),uuid(2),hex(Identity{102})};
TEST(RaucHealthRetention, KeepsCurrentMarkerAndPendingButRetiresUnreferencedTerminal) {
    Fixture f; f.add(1,101); f.add(2,102); f.add(3,103); f.add(4,104,true);
    const auto result=f.collect(pins); EXPECT_EQ(result.before,12U); EXPECT_EQ(result.removed,3U); EXPECT_EQ(result.after,9U);
    EXPECT_FALSE(f.has(records(1,101).admission_name));
    for (const auto boot : {2,3,4}) { EXPECT_TRUE(f.has(records(static_cast<unsigned char>(boot),static_cast<unsigned char>(boot+100)).intent_name)); }
}
TEST(RaucHealthRetention, CatchesUpBeyondOldQuotaInBoundedBatches) {
    Fixture f; for (unsigned char boot=1;boot<=80;++boot) { f.add(boot,static_cast<unsigned char>(boot+100)); }
    const auto result=f.collect({uuid(250),uuid(2),hex(Identity{102})});
    EXPECT_EQ(result.before,241U); EXPECT_EQ(result.after,4U); EXPECT_EQ(result.removed,237U); EXPECT_GT(result.transactions,1U);
    EXPECT_TRUE(f.has(records(2,102).receipt_name));
}
TEST(RaucHealthRetention, PendingQuotaAndScanOverflowFailWithoutEvictingEvidence) {
    Fixture f; for (unsigned char boot=1;boot<=62;++boot) { f.add(boot,static_cast<unsigned char>(boot+100),true); }
    EXPECT_ANY_THROW(f.collect({uuid(250),{}, {}})); EXPECT_TRUE(f.has(records(1,101).intent_name));
    EXPECT_FALSE(f.has(gc::manifest_name)); EXPECT_FALSE(f.has(gc::staging_name));
    Fixture overflow; for (unsigned char boot=1;boot<=86;++boot) { overflow.add(boot,static_cast<unsigned char>(boot+100)); }
    EXPECT_ANY_THROW(overflow.collect({uuid(250),{}, {}})); EXPECT_TRUE(overflow.has(records(1,101).receipt_name));
}
TEST(RaucHealthRetention, EveryTransactionCutResumesAndPreservesPinsAndPending) {
    for (const auto* point : {"staging_created","staging_synced","manifest_renamed","manifest_synced","file_removed","files_synced","manifest_removed","finished"}) {
        SCOPED_TRACE(point); Fixture f; f.add(1,101); f.add(2,102); f.add(3,103,true); bool cut{};
        EXPECT_ANY_THROW(f.collect(pins,[&](std::string_view stage,std::size_t) { if (stage==point && !cut) { cut=true; throw std::runtime_error("cut"); } }));
        ASSERT_TRUE(cut); EXPECT_NO_THROW(f.collect(pins));
        EXPECT_FALSE(f.has(records(1,101).intent_name)); EXPECT_FALSE(f.has(records(1,101).receipt_name)); EXPECT_FALSE(f.has(records(1,101).admission_name));
        EXPECT_TRUE(f.has(records(2,102).receipt_name)); EXPECT_TRUE(f.has(records(3,103).intent_name));
        EXPECT_FALSE(f.has(gc::manifest_name)); EXPECT_FALSE(f.has(gc::staging_name));
    }
}
TEST(RaucHealthRetention, ChangedPinsOrBatchHashBlockRecoveryBeforeAnyUnlink) {
    for (bool change_pins : {false,true}) {
        Fixture f; f.add(1,101); f.add(2,102);
        EXPECT_ANY_THROW(f.collect(pins,[](std::string_view stage,std::size_t) { if (stage=="manifest_synced") { throw std::runtime_error("cut"); } }));
        auto changed=pins;
        if (change_pins) { changed.marker_boot=uuid(1); changed.marker_operation=hex(Identity{101}); }
        else { f.write(records(1,101).receipt_name,records(1,101).receipt.dump()+" "); }
        EXPECT_ANY_THROW(f.collect(changed)); EXPECT_TRUE(f.has(records(1,101).intent_name)); EXPECT_TRUE(f.has(records(1,101).receipt_name));
    }
}
TEST(RaucHealthRetention, ResumesAfterLastPairUnlinkAndAdmissionOnlyTransaction) {
    for (bool admission_cut : {false,true}) {
        Fixture f; f.add(1,101); f.add(2,102); unsigned manifests{};
        EXPECT_ANY_THROW(f.collect(pins,[&](std::string_view stage,std::size_t index) {
            if (stage=="manifest_synced") { ++manifests; }
            if ((!admission_cut && stage=="file_removed" && index==1) || (admission_cut && stage=="manifest_synced" && manifests==2)) { throw std::runtime_error("cut"); }
        }));
        EXPECT_NO_THROW(f.collect(pins)); EXPECT_FALSE(f.has(records(1,101).admission_name)); EXPECT_TRUE(f.has(records(2,102).receipt_name));
    }
}
TEST(RaucHealthRetention, CorruptBootOrNewUnknownMetadataBlocksCommittedRecovery) {
    for (bool corrupt_boot : {false,true}) {
        Fixture f; f.add(1,101); f.add(2,102);
        EXPECT_ANY_THROW(f.collect(pins,[](std::string_view stage,std::size_t) { if (stage=="manifest_synced") { throw std::runtime_error("cut"); } }));
        if (corrupt_boot) { auto manifest=gc::json(f.read(gc::manifest_name)); manifest["files"][0]["boot"]=uuid(4); f.write(gc::manifest_name,manifest.dump()); }
        else { f.write("unexpected.json","{}"); }
        EXPECT_ANY_THROW(f.collect(pins)); EXPECT_TRUE(f.has(records(1,101).intent_name)); EXPECT_TRUE(f.has(records(1,101).receipt_name));
    }
}
TEST(RaucHealthRetention, MalformedManifestAndUnknownOrUnsafeMetadataCannotDelete) {
    for (unsigned kind=0;kind<6;++kind) {
        SCOPED_TRACE(kind); Fixture f; f.add(1,101); f.add(2,102);
        const auto name=records(1,101).receipt_name;
        if (kind==0) { f.write("unknown.json","{}"); }
        if (kind==1) { gc::need(!::symlinkat(name.c_str(),f.dir,"unexpected.json")); }
        if (kind==2) { gc::need(!::linkat(f.dir,name.c_str(),f.dir,"unexpected.json",0)); }
        if (kind==3) { gc::need(!::chmod((f.root/name).c_str(),0644)); }
        if (kind==4) { f.write(gc::manifest_name,"{\"format\":\"bad\",\"version\":1,\"files\":[]}"); }
        if (kind==5) { auto receipt=records(1,101).receipt; receipt["context"]["health_sequence"]=6; f.write(name,receipt.dump()); }
        EXPECT_ANY_THROW(f.collect(pins)); EXPECT_TRUE(f.has(records(1,101).intent_name));
    }
}
TEST(RaucHealthRetention, RequiresTheActualExclusiveOwnerLockAndPrivateDirectory) {
    Fixture f; const int other=::openat(f.dir,"owner.lock",O_RDWR|O_CLOEXEC); ASSERT_GE(other,0);
    EXPECT_ANY_THROW(gc::Journal(f.dir,other,::geteuid(),::getegid())); (void)::close(other);
    ASSERT_EQ(::chmod(f.root.c_str(),0755),0); EXPECT_ANY_THROW(f.collect({uuid(1),{}, {}}));
}
namespace no_effect = sbk::edge::rauc_health_no_effect;
Json outcome(Fixture& f, unsigned char boot = 1, unsigned char op = 101, no_effect::Cut cut = {}) {
    no_effect::Journal journal(f.dir, f.lease, ::geteuid(), ::getegid(), std::move(cut));
    return journal.resolve(hex(Identity{op}), uuid(boot), std::string(64, 'e'));
}
std::string outcome_name(unsigned char op = 101) { return "healthy-" + hex(Identity{op}) + "-outcome.json"; }
std::string stage_name(unsigned char op = 101) { return "healthy-" + hex(Identity{op}) + "-outcome.next"; }
TEST(RaucHealthNoEffect, PublishesIdempotentExactRawIntentBoundOutcomeWithoutReceipt) {
    Fixture f; f.add(1,101,true); const auto value = outcome(f);
    EXPECT_TRUE(record::same_no_effect(f.read(records(1,101).intent_name), value)); EXPECT_EQ(value.at("outcome"), "unchanged_observed");
    EXPECT_FALSE(f.has(records(1,101).receipt_name)); EXPECT_FALSE(f.has(stage_name())); EXPECT_EQ(outcome(f), value);
    EXPECT_NO_THROW(f.collect({uuid(1),{}, {}})); EXPECT_TRUE(f.has(outcome_name()));
    EXPECT_ANY_THROW(f.collect({uuid(2),uuid(1),hex(Identity{101})})); // No health marker may point at a no-effect result.
}
TEST(RaucHealthNoEffect, EveryPublicationCutRecoversFromPreimageWithoutRegrant) {
    for (const auto* point : {"staging_created", "staging_written", "staging_synced", "outcome_renamed", "directory_synced"}) {
        SCOPED_TRACE(point); Fixture f; f.add(1,101,true); bool cut{};
        EXPECT_ANY_THROW(outcome(f,1,101,[&](std::string_view stage) { if (stage == point) { cut = true; throw std::runtime_error("cut"); } }));
        ASSERT_TRUE(cut); no_effect::Journal journal(f.dir,f.lease,::geteuid(),::getegid());
        EXPECT_NO_THROW(journal.recover_staging(uuid(1),std::string(64,'e')));
        EXPECT_NO_THROW(outcome(f));
        EXPECT_FALSE(f.has(stage_name())); EXPECT_TRUE(f.has(outcome_name())); EXPECT_FALSE(f.has(records(1,101).receipt_name));
        EXPECT_TRUE(f.has(records(1,101).intent_name));
    }
}
TEST(RaucHealthNoEffect, UnknownSectorBootIntentOrSuccessfulReceiptCannotBeResolved) {
    Fixture f; f.add(1,101,true); no_effect::Journal journal(f.dir,f.lease,::geteuid(),::getegid());
    EXPECT_ANY_THROW(journal.resolve(hex(Identity{101}),uuid(2),std::string(64,'e')));
    EXPECT_ANY_THROW(journal.resolve(hex(Identity{101}),uuid(1),std::string(64,'d')));
    EXPECT_ANY_THROW(journal.resolve(hex(Identity{101}),uuid(1),std::string(64,'f')));
    EXPECT_ANY_THROW(journal.resolve(hex(Identity{102}),uuid(1),std::string(64,'e')));
    EXPECT_FALSE(f.has(outcome_name())); EXPECT_FALSE(f.has(stage_name()));
    f.write(records(1,101).receipt_name,records(1,101).receipt.dump()); EXPECT_ANY_THROW(outcome(f));
}
TEST(RaucHealthNoEffect, PartialStagingIsRecoveredOnlyWithExactBootPreimageAndProtectedFile) {
    Fixture f; f.add(1,101,true); f.write(stage_name(),"{partial");
    no_effect::Journal journal(f.dir,f.lease,::geteuid(),::getegid());
    EXPECT_ANY_THROW(journal.recover_staging(uuid(2),std::string(64,'e'))); EXPECT_TRUE(f.has(stage_name()));
    EXPECT_ANY_THROW(journal.recover_staging(uuid(1),std::string(64,'f'))); EXPECT_TRUE(f.has(stage_name()));
    ASSERT_EQ(::chmod((f.root/stage_name()).c_str(),0644),0);
    EXPECT_ANY_THROW(journal.recover_staging(uuid(1),std::string(64,'e'))); EXPECT_TRUE(f.has(stage_name()));
    ASSERT_EQ(::chmod((f.root/stage_name()).c_str(),0600),0);
    EXPECT_EQ(journal.recover_staging(uuid(1),std::string(64,'e')),1U); EXPECT_TRUE(f.has(outcome_name()));
}
TEST(RaucHealthNoEffect, ChangedIntentAndConflictingOutcomeAreNotReinterpretedAsPending) {
    Fixture f; f.add(1,101,true); (void)outcome(f); const auto original = f.read(records(1,101).intent_name);
    f.write(records(1,101).intent_name, original + " "); EXPECT_ANY_THROW(outcome(f));
    EXPECT_ANY_THROW(f.collect({uuid(1),{}, {}}));
    f.write(records(1,101).intent_name, original); f.write(records(1,101).receipt_name, records(1,101).receipt.dump());
    EXPECT_ANY_THROW(outcome(f));
    EXPECT_ANY_THROW(f.collect({uuid(1),{}, {}})); EXPECT_TRUE(f.has(outcome_name()));
}
TEST(RaucHealthNoEffect, OutcomeSchemaIsClosedAndCannotClaimSuccessOrUnquiescedChild) {
    Fixture f; f.add(1,101,true); const auto original = outcome(f);
    for (const auto* field : {"child_quiesced", "no_regrant", "completion_ack_used", "production_admission"}) {
        auto value = original; value[field] = !value.at(field).get<bool>(); EXPECT_FALSE(record::parse(value.dump(),record::Kind::no_effect));
    }
    auto value = original; value["version"] = 2; EXPECT_FALSE(record::parse(value.dump(),record::Kind::no_effect));
    value = original; value["outcome"] = "confirmed"; EXPECT_FALSE(record::parse(value.dump(),record::Kind::no_effect));
    value = original; value["unknown"] = true; EXPECT_FALSE(record::parse(value.dump(),record::Kind::no_effect));
    value = original; value["intent_sha256"] = std::string(64,'a'); EXPECT_FALSE(record::same_no_effect(f.read(records(1,101).intent_name),value));
}
TEST(RaucHealthNoEffect, UnsafeFileAndForeignLeaseAreRejectedBeforePublication) {
    for (const auto* unsafe : {"symlink", "hardlink", "permissions"}) {
        Fixture f; f.add(1,101,true); const auto path = f.root/records(1,101).intent_name;
        if (std::string_view(unsafe)=="symlink") { std::filesystem::rename(path,f.root/"original"); std::filesystem::create_symlink("original",path); }
        else if (std::string_view(unsafe)=="hardlink") { std::filesystem::create_hard_link(path,f.root/"alias"); }
        else { ASSERT_EQ(::chmod(path.c_str(),0644),0); }
        EXPECT_ANY_THROW(outcome(f)); EXPECT_FALSE(f.has(outcome_name()));
    }
    Fixture f; const int other=::openat(f.dir,"owner.lock",O_RDWR|O_CLOEXEC); ASSERT_GE(other,0);
    EXPECT_ANY_THROW(no_effect::Journal(f.dir,other,::geteuid(),::getegid())); (void)::close(other);
}
TEST(RaucHealthNoEffect, StagingConflictUnknownMetadataAndUnsafePublishedOutcomePreserveEvidence) {
    for (const auto* conflict : {"unexpected.json", "health-gc.json", "health-gc.next.json"}) {
        Fixture f; f.add(1,101,true); f.write(stage_name(),"{"); f.write(conflict,"{}");
        no_effect::Journal journal(f.dir,f.lease,::geteuid(),::getegid());
        EXPECT_ANY_THROW(journal.recover_staging(uuid(1),std::string(64,'e')));
        EXPECT_TRUE(f.has(stage_name())); EXPECT_FALSE(f.has(outcome_name()));
    }
    Fixture f; f.add(1,101,true); (void)outcome(f); f.write(stage_name(),"{");
    no_effect::Journal journal(f.dir,f.lease,::geteuid(),::getegid());
    EXPECT_ANY_THROW(journal.recover_staging(uuid(1),std::string(64,'e')));
    EXPECT_TRUE(f.has(stage_name())); ASSERT_TRUE(std::filesystem::remove(f.root/stage_name()));
    ASSERT_EQ(::chmod((f.root/outcome_name()).c_str(),0644),0); EXPECT_ANY_THROW(outcome(f));
    EXPECT_TRUE(f.has(outcome_name())); EXPECT_TRUE(f.has(records(1,101).intent_name));
}
TEST(RaucHealthRetention, OutcomeGcUsesVersionTwoAndRecoversEveryUnlinkBoundary) {
    for (const auto* point : {"staging_created","staging_synced","manifest_renamed","manifest_synced","file_removed","files_synced","manifest_removed","finished"}) {
        SCOPED_TRACE(point); Fixture f; f.add(1,101,true); (void)outcome(f); f.add(2,102); bool cut{};
        EXPECT_ANY_THROW(f.collect({uuid(2),uuid(2),hex(Identity{102})},[&](std::string_view stage,std::size_t) {
            if (stage=="manifest_synced") { EXPECT_EQ(gc::json(f.read(gc::manifest_name)).at("version"),2); }
            if (stage==point && !cut) { cut=true; throw std::runtime_error("cut"); }
        }));
        ASSERT_TRUE(cut); EXPECT_NO_THROW(f.collect({uuid(2),uuid(2),hex(Identity{102})}));
        EXPECT_FALSE(f.has(outcome_name())); EXPECT_FALSE(f.has(records(1,101).intent_name)); EXPECT_FALSE(f.has(records(1,101).admission_name));
        EXPECT_TRUE(f.has(records(2,102).receipt_name));
    }
}
TEST(RaucHealthRetention, OutcomeGcRejectsUnknownVersionAndChangedIntentHashBeforeDelete) {
    for (bool version : {false,true}) {
        Fixture f; f.add(1,101,true); (void)outcome(f);
        EXPECT_ANY_THROW(f.collect({uuid(2),{},{}},[](std::string_view stage,std::size_t) { if (stage=="manifest_synced") { throw std::runtime_error("cut"); } }));
        if (version) { auto manifest=gc::json(f.read(gc::manifest_name)); manifest["version"]=3; f.write(gc::manifest_name,manifest.dump()); }
        else { auto value=gc::json(f.read(outcome_name())); value["intent_sha256"]=std::string(64,'a'); f.write(outcome_name(),value.dump()); }
        EXPECT_ANY_THROW(f.collect({uuid(2),{}, {}})); EXPECT_TRUE(f.has(records(1,101).intent_name)); EXPECT_TRUE(f.has(outcome_name()));
    }
}
} // namespace
