#include "rauc_candidate_reader.hpp"
#include <gtest/gtest.h>
#include <fstream>
#include <cstdlib>
#include <thread>
#include <vector>

namespace {
namespace wire=sbk::edge::candidate_reader_wire;
namespace record=sbk::edge::boot_effect_record;
using namespace sbk::edge::boot_effect_lab;
Json request() {
    return {{"format","sbk.edge.qemu.candidate-reader-request"},{"version",1},{"operation",std::string(32,'1')},
        {"selector","valid"},{"boot","11111111-1111-4111-8111-111111111111"},{"policy_sha256",std::string(64,'a')},
        {"active_sha256",std::string(64,'b')},{"bundle_sha256",std::string(64,'c')},{"bundle_bytes",8192},
        {"issued_monotonic_ms",1000},{"issued_boottime_ms",2000},{"deadline_ms",91000}};
}
Json result(const Json& q) {
    return {{"format","sbk.edge.qemu.candidate-reader-result"},{"version",1},{"operation",q.at("operation")},
        {"selector",q.at("selector")},{"boot",q.at("boot")},{"reader_pid",123},{"request_sha256",record::sha(q.dump())},
        {"active_sha256",q.at("active_sha256")},{"bundle_sha256",q.at("bundle_sha256")},{"expected_image_sha256",std::string(64,'d')},
        {"image_sha256",std::string(64,'d')},{"decision","compatible"},{"stage","accepted"},{"signature_verified",true},
        {"image_verified",true},{"metadata_bound",true},{"inventory_sha256",std::string(64,'e')},
        {"current_helper_sha256",std::string(64,'1')},{"candidate_helper_sha256",std::string(64,'2')},
        {"current_note_sha256",std::string(64,'3')},{"candidate_note_sha256",std::string(64,'4')},
        {"namespace_private",true},{"mappings_restored",true},{"candidate_executed",false},{"sampled_monotonic_ms",1001},
        {"assessment","compatible"},{"actual_writers_declared",true}};
}
TEST(CandidateReaderRequest, ClosedTypesLimitsAndOriginalDeadline) {
    EXPECT_NO_THROW(wire::request(request()));
    for (const auto& change:{Json(true),Json(0),Json(4096),Json(256*1024*1024+1)}) {
        auto value=request(); value["bundle_bytes"]=change; EXPECT_ANY_THROW(wire::request(value));
    }
    auto value=request(); value["selector"]="../valid";
    EXPECT_ANY_THROW(wire::request(value));
    value=request(); value["deadline_ms"]=91001;
    EXPECT_ANY_THROW(wire::request(value));
    value=request(); value["issued_boottime_ms"]=999;
    EXPECT_ANY_THROW(wire::request(value));
    value=request(); value["extra"]=true;
    EXPECT_ANY_THROW(wire::request(value));
}
TEST(CandidateReaderRequest, SameDescriptorSealsPreventMutationAndUnsealedInputFails) {
    auto fd=wire::sealed_request(request()); EXPECT_EQ(wire::read_request(fd.get()),request());
    EXPECT_EQ(::pwrite(fd.get(),"x",1,0),-1); EXPECT_EQ(errno,EPERM);
    EXPECT_EQ(::ftruncate(fd.get(),0),-1); EXPECT_EQ(errno,EPERM);
    auto unsealed=wire::reply();
    EXPECT_ANY_THROW(wire::read_request(unsealed.get()));
}
TEST(CandidateReaderRequest, FutureClockCannotAuthorizeDispatch) {
    Clock clock; const auto now=clock.now(); ASSERT_TRUE(now); auto value=request();
    value["issued_monotonic_ms"]=now->monotonic_ms+10000;
    value["issued_boottime_ms"]=now->boottime_ms+10000;
    value["deadline_ms"]=now->monotonic_ms+10000+wire::lifetime_ms;
    EXPECT_ANY_THROW(wire::live(value,clock));
}
TEST(CandidateReaderReply, FramingSealsAndPaddingAreEnforced) {
    const auto q=request(), proof=result(q); auto fd=wire::reply(); wire::write_reply(fd.get(),proof);
    EXPECT_EQ(wire::read_reply(fd.get()),proof);
    EXPECT_EQ(::pwrite(fd.get(),"x",1,0),-1); EXPECT_EQ(errno,EPERM);
    auto malformed=wire::reply(); wire::write_reply(malformed.get(),proof);
    ASSERT_EQ(::pwrite(malformed.get(),"x",1,4095),1);
    EXPECT_ANY_THROW(wire::read_reply(malformed.get()));
    auto empty=wire::reply();
    EXPECT_ANY_THROW(wire::read_reply(empty.get()));
}
TEST(CandidateReaderReply, ScopePidDeadlinesAndCleanupCannotBeSubstituted) {
    const auto q=request(); const auto expected=std::string(64,'d');
    EXPECT_NO_THROW(wire::result(result(q),q,123,expected));
    for (const auto* field:{"request_sha256","active_sha256","bundle_sha256","expected_image_sha256"}) {
        auto proof=result(q); proof[field]=std::string(64,'f'); EXPECT_ANY_THROW(wire::result(proof,q,123,expected));
    }
    for (const auto* field:{"namespace_private","mappings_restored","actual_writers_declared"}) {
        auto proof=result(q); proof[field]=false; EXPECT_ANY_THROW(wire::result(proof,q,123,expected));
    }
    auto proof=result(q); proof["reader_pid"]=124;
    EXPECT_ANY_THROW(wire::result(proof,q,123,expected));
    proof=result(q); proof["sampled_monotonic_ms"]=91000;
    EXPECT_ANY_THROW(wire::result(proof,q,123,expected));
    proof=result(q); proof["candidate_executed"]=true;
    EXPECT_ANY_THROW(wire::result(proof,q,123,expected));
    proof=result(q); proof["signature_verified"]=false;
    EXPECT_ANY_THROW(wire::result(proof,q,123,expected));
}
TEST(CandidateReaderReply, BundleDenialCannotClaimVerifiedImageOrInventory) {
    const auto q=request(); auto proof=result(q); proof["decision"]="denied"; proof["stage"]="bundle";
    proof["signature_verified"]=false; proof["image_verified"]=false; proof["metadata_bound"]=false;
    for (const auto* key:{"image_sha256","inventory_sha256","current_helper_sha256","candidate_helper_sha256","current_note_sha256","candidate_note_sha256","actual_writers_declared"}) { proof[key]=nullptr; }
    proof["assessment"]="not_evaluated";
    EXPECT_NO_THROW(wire::result(proof,q,123,std::string(64,'d')));
    proof["inventory_sha256"]=std::string(64,'e');
    EXPECT_ANY_THROW(wire::result(proof,q,123,std::string(64,'d')));
}
TEST(CandidateReaderMount, PinnedRaucUsesExactBundleDirectoryAndRejectsOtherEntries) {
    char pattern[]="/tmp/sbk-candidate-mount-XXXXXX"; const auto* raw=::mkdtemp(pattern); ASSERT_NE(raw,nullptr);
    const std::filesystem::path root(raw);
    struct Cleanup { std::filesystem::path path; ~Cleanup() { std::error_code error; std::filesystem::remove_all(path,error); } } cleanup{root};
    namespace candidate=sbk::edge::candidate_reader_lab;
    EXPECT_TRUE(candidate::mount_point(root.string()).empty());
    std::filesystem::create_directory(root/"bundle");
    EXPECT_EQ(candidate::mount_point(root.string()),(root/"bundle").string());
    std::filesystem::create_directory(root/"bundle.extra");
    EXPECT_ANY_THROW(candidate::mount_point(root.string()));
    std::filesystem::remove(root/"bundle.extra"); std::filesystem::remove(root/"bundle");
    std::filesystem::create_directory_symlink("/tmp",root/"bundle");
    EXPECT_ANY_THROW(candidate::mount_point(root.string()));
}
TEST(CandidateReaderMappings, UnboundLoopsAreAbsentAndActiveMappingsArePreserved) {
    char pattern[]="/tmp/sbk-candidate-mappings-XXXXXX"; const auto* raw=::mkdtemp(pattern); ASSERT_NE(raw,nullptr);
    const std::filesystem::path root(raw);
    struct Cleanup { std::filesystem::path path; ~Cleanup() { std::error_code error; std::filesystem::remove_all(path,error); } } cleanup{root};
    for (const auto* name:{"loop0/loop","loop1/loop","dm-0/dm"}) { std::filesystem::create_directories(root/name); }
    { std::ofstream file(root/"loop0/loop/backing_file"); }
    { std::ofstream file(root/"loop1/loop/backing_file"); file<<"/signed-bundle\n"; }
    { std::ofstream file(root/"dm-0/dm/name"); file<<"verified-bundle\n"; }
    const auto values=sbk::edge::candidate_reader_lab::mapping_scan(root);
    EXPECT_EQ(values,(std::set<std::string>{"loop1:/signed-bundle\n","dm-0:verified-bundle\n"}));
}
TEST(CandidateReaderMappings, TransientRemovalRequiresTwoStableSnapshotsAndPersistentErrorsFail) {
    namespace candidate=sbk::edge::candidate_reader_lab;
    unsigned calls{};
    const auto values=candidate::stable_mappings([&] {
        if (++calls==1) { throw std::system_error(EINVAL,std::generic_category()); }
        return std::set<std::string>{"dm-0:verified"};
    });
    EXPECT_EQ(calls,3U); EXPECT_EQ(values,(std::set<std::string>{"dm-0:verified"}));
    EXPECT_ANY_THROW(candidate::stable_mappings([]() -> std::set<std::string> { throw std::system_error(EACCES,std::generic_category()); }));
    EXPECT_ANY_THROW(candidate::stable_mappings([]() -> std::set<std::string> { throw std::system_error(EIO,std::generic_category()); },1ms));
}
TEST(CandidateReaderMappings, SlowSecondSnapshotCannotReturnAfterOriginalDeadline) {
    namespace candidate=sbk::edge::candidate_reader_lab;
    unsigned calls{};
    EXPECT_ANY_THROW(candidate::stable_mappings([&] {
        if (++calls==2) { std::this_thread::sleep_for(60ms); }
        return std::set<std::string>{"dm-0:bound"};
    },30ms));
}
TEST(CandidateReaderMappings, BaselineWaitPassesRemainingBudgetAndRejectsLateSuccess) {
    namespace candidate=sbk::edge::candidate_reader_lab;
    std::vector<std::chrono::milliseconds> budgets;
    EXPECT_ANY_THROW(candidate::wait_for_baseline([&](std::chrono::milliseconds remaining) {
        budgets.push_back(remaining);
        if (budgets.size()>1) { std::this_thread::sleep_for(60ms); return std::set<std::string>{}; }
        return std::set<std::string>{"dm-0:bound"};
    },{},30ms));
    if (budgets.size()==2) { EXPECT_LT(budgets[1],budgets[0]); }
}
}
