#include <sbk_edge/update/config_branch_publication.hpp>
#include "support/durable_test_support.hpp"
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <limits>
#include <sys/wait.h>
#include <tuple>

namespace {
using namespace sbk::edge;
using namespace storage;
using file_test::identifier;
using platform::FileError;
using update::RootConfigPublicationPhase;
ConfigBranchSlotSelection anchor(){return {"slot-a",std::string(64,'a'),0,{}, {},identifier(10),identifier(11),1,{identifier(12),"local",identifier(13),1,identifier(14)}, {}};}
ConfigBranchSlotSelection target(){return {"slot-b",std::string(64,'b'),1,identifier(30),identifier(31),identifier(32),identifier(11),1,
    {identifier(33),"local",identifier(34),1,identifier(35)},ConfigBranchPreparedReference{identifier(36),std::string(64,'c')}};}
class PublicationFixture {
public:
    file_test::TempRoot context_root,selection_root;
    std::shared_ptr<file_test::FaultControl> context_faults=std::make_shared<file_test::FaultControl>(),selection_faults=std::make_shared<file_test::FaultControl>();
    std::unique_ptr<update::RootConfigPublisher> publisher;
    ConfigInstallContext initial_context{identifier(1),1,{{anchor().slot,anchor().release_sha256,0,{}, {}}}};
    ConfigBranchSelections initial_selection{identifier(2),identifier(3),1,{anchor()}};
    update::RootConfigPublicationRequest request{"slot-a",1,1,target()};
    PublicationFixture(){
        {auto fs=file_test::files(context_root.path);}{auto fs=file_test::files(selection_root.path);}
        file_test::put(context_root.path/"install-context.json",*encode_config_install_context(initial_context));
        file_test::put(selection_root.path/"selection.json",*encode_config_branch_selections(initial_selection));make();
    }
    void make(std::uint64_t floor=64U*1024U){publisher=std::make_unique<update::RootConfigPublisher>(
        std::make_unique<file_test::FaultFiles>(file_test::files(context_root.path),context_faults),
        std::make_unique<file_test::FaultFiles>(file_test::files(selection_root.path),selection_faults),floor);}
    void restart(){publisher.reset();context_faults->fault={};context_faults->observe={};selection_faults->fault={};selection_faults->observe={};make();}
    void unchanged(){
        EXPECT_EQ(file_test::get(context_root.path/"install-context.json"),*encode_config_install_context(initial_context));
        EXPECT_EQ(file_test::get(selection_root.path/"selection.json"),*encode_config_branch_selections(initial_selection));
    }
    void source_preserved(){
        const auto current=publisher->inspect();ASSERT_TRUE(current.context);ASSERT_TRUE(current.selection);
        EXPECT_EQ(current.context->slots[0],initial_context.slots[0]);EXPECT_EQ(current.selection->selections().slots[0],anchor());
    }
};
class RootPublication : public ::testing::Test,protected PublicationFixture {};
TEST(RootContextCodec, CanonicalEncodingKeepsExistingVersionAndIntegerBounds) {
    ConfigInstallContext context{identifier(1),std::numeric_limits<std::uint64_t>::max(),
        {{"slot-b",std::string(64,'b'),12,identifier(2),identifier(3)},{"slot-a",std::string(64,'a'),0,{}, {}}}};
    const auto raw=encode_config_install_context(context);ASSERT_TRUE(raw);
    const auto parsed=parse_config_install_context(*raw);ASSERT_TRUE(parsed.context);
    EXPECT_EQ(parsed.context->slots[0].slot,"slot-a");EXPECT_EQ(parsed.context->revision,context.revision);
    EXPECT_EQ(encode_config_install_context(*parsed.context),raw);
    context.slots[0].operation_id.reset();EXPECT_FALSE(encode_config_install_context(context));
}
TEST_F(RootPublication, ReservesBothBeforeWritingAndPublishesOnlyTargetThenReopens) {
    bool a=false,b=false;unsigned appends=0;
    context_faults->observe=[&](auto method,auto,bool after){if(method=="reserve"&&after){a=true;}if(method=="reserved_append"&&!after){EXPECT_TRUE(a&&b);++appends;}};
    selection_faults->observe=[&](auto method,auto,bool after){if(method=="reserve"&&after){b=true;}if(method=="reserved_append"&&!after){EXPECT_TRUE(a&&b);++appends;}};
    const auto saved=publisher->publish(request);ASSERT_EQ(saved.outcome,StoreOutcome::saved);ASSERT_EQ(saved.phase,RootConfigPublicationPhase::complete);
    ASSERT_TRUE(saved.context);ASSERT_TRUE(saved.selection);EXPECT_EQ(appends,2U);EXPECT_EQ(saved.context->revision,2U);EXPECT_EQ(saved.selection->selections().revision,2U);
    EXPECT_EQ(saved.selection->selections().slots[1],request.target);source_preserved();restart();
    unsigned copies=0;context_faults->observe=selection_faults->observe=[&](auto method,auto,bool after){if(method=="reserved_append"&&after){++copies;}};
    const auto repeat=publisher->publish(request);EXPECT_EQ(repeat.outcome,StoreOutcome::loaded);EXPECT_EQ(copies,0U);EXPECT_FALSE(repeat.resumed_context_only);source_preserved();
}
TEST_F(RootPublication, SecondRootReservationFailureCannotPublishEitherActiveFile) {
    selection_faults->fault=[](auto method,auto,bool after)->std::optional<FileError>{if(method=="reserve"&&!after){return FileError::no_space;}return {};};
    const auto failed=publisher->publish(request);EXPECT_EQ(failed.outcome,StoreOutcome::capacity);EXPECT_NE(failed.phase,RootConfigPublicationPhase::complete);unchanged();
    restart();ASSERT_EQ(publisher->publish(request).outcome,StoreOutcome::saved);source_preserved();
}
TEST_F(RootPublication, PartialContextCommitIsDetectedAndResumesExistingBytesWithoutCopy) {
    selection_faults->fault=[](auto method,auto,bool after)->std::optional<FileError>{if(method=="replace"&&!after){return FileError::io;}return {};};
    EXPECT_EQ(publisher->publish(request).outcome,StoreOutcome::commit_indeterminate);restart();
    const auto partial=publisher->inspect();ASSERT_EQ(partial.outcome,StoreOutcome::maintenance);EXPECT_EQ(partial.phase,RootConfigPublicationPhase::incomplete);
    ASSERT_TRUE(partial.context);ASSERT_TRUE(partial.selection);EXPECT_EQ(partial.context->revision,2U);EXPECT_EQ(partial.selection->selections().revision,1U);
    unsigned copies=0,reservations=0;context_faults->observe=selection_faults->observe=[&](auto method,auto,bool after){if(after&&method=="reserved_append"){++copies;}if(after&&method=="reserve"){++reservations;}};
    const auto resumed=publisher->publish(request);ASSERT_EQ(resumed.outcome,StoreOutcome::saved);EXPECT_TRUE(resumed.resumed_context_only);EXPECT_EQ(copies,0U);EXPECT_EQ(reservations,0U);source_preserved();
}
TEST(RootPublicationFaults, EachRenameFailureBeforeOrAfterCanReconcileWithoutRecopying) {
    for(unsigned root=0;root<2;++root){for(bool after:{false,true}){
        SCOPED_TRACE(root);
        SCOPED_TRACE(after);PublicationFixture h;
        auto control=root==0?h.context_faults:h.selection_faults;bool fired=false;
        control->fault=[&](auto method,auto,bool past)->std::optional<FileError>{if(!fired&&method=="replace"&&past==after){fired=true;return FileError::io;}return {};};
        EXPECT_EQ(h.publisher->publish(h.request).outcome,StoreOutcome::commit_indeterminate);ASSERT_TRUE(fired);h.restart();
        unsigned copies=0;h.context_faults->observe=h.selection_faults->observe=[&](auto method,auto,bool past){if(method=="reserved_append"&&past){++copies;}};
        const auto retry=h.publisher->publish(h.request);EXPECT_TRUE(retry.outcome==StoreOutcome::saved||retry.outcome==StoreOutcome::loaded);EXPECT_EQ(copies,0U);h.source_preserved();
    }}
}
TEST(RootPublicationFaults, AppendAndFinishFailureBeforePublicationPreserveBothActiveFiles) {
    for(unsigned root=0;root<2;++root){for(const auto method:{"reserved_append","reserved_finish"}){for(bool after:{false,true}){
        SCOPED_TRACE(root);
        SCOPED_TRACE(method);
        SCOPED_TRACE(after);PublicationFixture h;auto faults=root==0?h.context_faults:h.selection_faults;bool fired=false;
        faults->fault=[&](auto call,auto,bool past)->std::optional<FileError>{if(!fired&&call==method&&past==after){fired=true;return FileError::no_space;}return {};};
        const auto failed=h.publisher->publish(h.request);ASSERT_TRUE(fired);EXPECT_EQ(failed.outcome,StoreOutcome::capacity);h.unchanged();
        h.restart();ASSERT_EQ(h.publisher->publish(h.request).outcome,StoreOutcome::saved);h.source_preserved();
    }}}
}
TEST(RootPublicationFaults, DirectorySyncBeforeAndAfterPublicationHasCorrectUncertainty) {
    for(unsigned root=0;root<2;++root){for(unsigned failing_sync:{2U,3U}){
        SCOPED_TRACE(root);
        SCOPED_TRACE(failing_sync);PublicationFixture h;auto faults=root==0?h.context_faults:h.selection_faults;unsigned syncs=0;
        faults->fault=[&](auto method,auto,bool after)->std::optional<FileError>{if(method=="sync"&&!after&&++syncs==failing_sync){return FileError::io;}return {};};
        const auto failed=h.publisher->publish(h.request);ASSERT_GE(syncs,failing_sync);
        EXPECT_EQ(failed.outcome,failing_sync==2?StoreOutcome::io_failed:StoreOutcome::commit_indeterminate);
        if(failing_sync==2){h.unchanged();}h.restart();
        const auto retry=h.publisher->publish(h.request);EXPECT_TRUE(retry.outcome==StoreOutcome::saved||retry.outcome==StoreOutcome::loaded);h.source_preserved();
    }}
}
TEST_F(RootPublication, CancellationAfterContextRenameLeavesSourceAndResumableSelection) {
    std::stop_source stop;FileOperation op;op.stop=stop.get_token();
    context_faults->observe=[&](auto method,auto,bool after){if(method=="replace"&&after){stop.request_stop();}};
    const auto failed=publisher->publish(request,op);EXPECT_EQ(failed.outcome,StoreOutcome::commit_indeterminate);EXPECT_NE(failed.phase,RootConfigPublicationPhase::complete);
    restart();const auto retry=publisher->publish(request);ASSERT_EQ(retry.outcome,StoreOutcome::saved);EXPECT_TRUE(retry.resumed_context_only);source_preserved();
}
TEST_F(RootPublication, ReversePartialAndCounterConflictsDoNotRepairOrPublish) {
    for(unsigned i=0;i<5;++i){auto bad=request;
        if(i==0){++bad.context_revision;}if(i==1){++bad.selection_revision;}if(i==2){bad.context_revision=0;}
        if(i==3){bad.context_revision=std::numeric_limits<std::uint64_t>::max();}if(i==4){bad.source_slot="unknown";}
        SCOPED_TRACE(i);EXPECT_NE(publisher->publish(bad).outcome,StoreOutcome::saved);unchanged();
    }
    auto reverse=initial_selection;reverse.revision=2;reverse.slots.push_back(target());
    file_test::put(selection_root.path/"selection.json",*encode_config_branch_selections(reverse));
    const auto before=file_test::get(selection_root.path/"selection.json");EXPECT_EQ(publisher->publish(request).outcome,StoreOutcome::conflict);
    EXPECT_EQ(file_test::get(selection_root.path/"selection.json"),before);
}
TEST_F(RootPublication, SourceAliasInvalidPreparedIdentityAndGenerationReplayReject) {
    for(unsigned i=0;i<7;++i){auto bad=request;
        if(i==0){bad.target.slot=bad.source_slot;}if(i==1){bad.target.branch_id=anchor().branch_id;}
        if(i==2){bad.target.initial_version.store_id=anchor().initial_version.store_id;}if(i==3){bad.target.prepared.reset();}
        if(i==4){bad.target.install_operation_id=bad.target.prepared->operation_id;}if(i==5){bad.target.job_id.reset();}if(i==6){bad.target.reset_generation=0;}
        SCOPED_TRACE(i);EXPECT_NE(publisher->publish(bad).outcome,StoreOutcome::saved);unchanged();
    }
    ASSERT_EQ(publisher->publish(request).outcome,StoreOutcome::saved);auto stale=request;stale.context_revision=2;stale.selection_revision=2;
    EXPECT_EQ(publisher->publish(stale).outcome,StoreOutcome::conflict);source_preserved();
}
TEST_F(RootPublication, MissingProvisioningAndTempQuotaNeverCreateFactoryAnchors) {
    for(unsigned i=1;i<=8;++i){file_test::put(context_root.path/("install-"+identifier(i)+".tmp"),"partial");}
    EXPECT_EQ(publisher->publish(request).outcome,StoreOutcome::capacity);unchanged();
    EXPECT_EQ(std::distance(std::filesystem::directory_iterator(context_root.path),std::filesystem::directory_iterator{}),10);
    std::filesystem::remove(selection_root.path/"selection.json");EXPECT_EQ(publisher->publish(request).outcome,StoreOutcome::recovery_required);
    EXPECT_FALSE(std::filesystem::exists(selection_root.path/"selection.json"));
}
TEST_F(RootPublication, UnsupportedAllocationAndFreeFloorCannotFallBackToWriteNew) {
    unsigned writes=0;context_faults->observe=selection_faults->observe=[&](auto method,auto,bool){if(method=="write"){++writes;}};
    context_faults->fault=[](auto method,auto,bool after)->std::optional<FileError>{if(method=="reserve"&&!after){return FileError::unsupported;}return {};};
    EXPECT_EQ(publisher->publish(request).outcome,StoreOutcome::unsupported);EXPECT_EQ(writes,0U);unchanged();
    publisher.reset();context_faults->fault={};make(std::numeric_limits<std::uint64_t>::max());
    EXPECT_EQ(publisher->publish(request).outcome,StoreOutcome::capacity);unchanged();
}
TEST_F(RootPublication, PreparedTempTamperBeforePublishCannotDamageActiveSourceMetadata) {
    bool fired=false;selection_faults->observe=[&](auto method,auto,bool after){if(!fired&&method=="reserved_finish"&&after){
        fired=true;for(const auto& entry:std::filesystem::directory_iterator(context_root.path)){
            const auto name=entry.path().filename().string();
            if(name.starts_with("install-")&&name.ends_with(".tmp")){file_test::put(entry.path(),"corrupt");}
        }
    }};
    EXPECT_EQ(publisher->publish(request).outcome,StoreOutcome::conflict);ASSERT_TRUE(fired);unchanged();
}
TEST_F(RootPublication, ExistingRawMetadataCasAndCancelledAdmissionFencePublish) {
    std::stop_source stop;stop.request_stop();FileOperation op;op.stop=stop.get_token();
    EXPECT_EQ(publisher->publish(request,op).outcome,StoreOutcome::cancelled);unchanged();
    bool changed=false;selection_faults->observe=[&](auto method,auto,bool after){if(!changed&&method=="reserved_finish"&&after){
        changed=true;file_test::put(selection_root.path/"selection.json",*encode_config_branch_selections(initial_selection)+" ");
    }};
    EXPECT_EQ(publisher->publish(request).outcome,StoreOutcome::conflict);EXPECT_TRUE(changed);
    EXPECT_EQ(file_test::get(context_root.path/"install-context.json"),*encode_config_install_context(initial_context));
}
class RootJobPublication : public ::testing::Test,protected PublicationFixture {
public:
    file_test::TempRoot job_root;
    std::shared_ptr<file_test::FaultControl> job_faults=std::make_shared<file_test::FaultControl>();
    std::string reservation_id=identifier(70);
    RootJobPublication(){publisher.reset();{auto fs=file_test::files(job_root.path);}context_faults->forward_record_operations=true;
        selection_faults->forward_record_operations=true;job_faults->forward_record_operations=true;make_job();}
    void make_job(){publisher=std::make_unique<update::RootConfigPublisher>(
        std::make_unique<file_test::FaultFiles>(file_test::files(context_root.path),context_faults),
        std::make_unique<file_test::FaultFiles>(file_test::files(selection_root.path),selection_faults),
        std::make_unique<file_test::FaultFiles>(file_test::files(job_root.path),job_faults));}
    void restart_job(){publisher.reset();for(const auto& faults:{context_faults,selection_faults,job_faults}){faults->fault={};faults->observe={};}make_job();}
    auto reserve(){return publisher->reserve_job(reservation_id,request);}
    auto manifest() const{return job_root.path/("reservation-"+reservation_id)/"manifest.json";}
    auto stage(bool context) const{return (context?context_root.path:selection_root.path)/((context?"install-":"selection-")+reservation_id+".tmp");}
    platform::FileNodeId node(const std::filesystem::path& path) const {struct stat info{};
        if(::stat(path.c_str(),&info)!=0){throw std::runtime_error("publication fixture node");}
        return {static_cast<std::uint64_t>(info.st_dev),static_cast<std::uint64_t>(info.st_ino)};}
    void no_new_reservations(unsigned& calls){context_faults->observe=selection_faults->observe=[&](auto method,auto,bool after){
        if(after&&(method=="reserve"||method=="reserve_records")){++calls;}};}
};
TEST_F(RootJobPublication, RequiresDurableJobAndConsumesExactlyTheTwoReservedInodes) {
    EXPECT_EQ(publisher->publish(request).outcome,StoreOutcome::maintenance);unchanged();unsigned writes=0;
    context_faults->observe=selection_faults->observe=[&](auto method,auto,bool after){if(after&&method=="record_write"){++writes;}};
    const auto held=reserve();ASSERT_EQ(held.outcome,StoreOutcome::saved);ASSERT_TRUE(held.reservation);EXPECT_TRUE(held.reservation->valid());
    EXPECT_EQ(held.reservation->id(),reservation_id);EXPECT_EQ(held.reservation->request(),request);EXPECT_FALSE(held.reservation->metadata_complete());
    const auto a=node(stage(true)),b=node(stage(false));EXPECT_EQ(writes,0U);EXPECT_TRUE(std::filesystem::exists(manifest()));unchanged();
    ASSERT_EQ(publisher->publish(request).outcome,StoreOutcome::saved);EXPECT_EQ(writes,2U);
    EXPECT_EQ(node(context_root.path/"install-context.json"),a);EXPECT_EQ(node(selection_root.path/"selection.json"),b);
    EXPECT_FALSE(std::filesystem::exists(stage(true)));EXPECT_FALSE(std::filesystem::exists(stage(false)));
    EXPECT_TRUE(held.reservation->valid());EXPECT_TRUE(held.reservation->metadata_complete());source_preserved();
    EXPECT_EQ(publisher->publish(request).outcome,StoreOutcome::loaded);EXPECT_EQ(writes,2U);
    unsigned mutations=0;context_faults->observe=selection_faults->observe=job_faults->observe=[&](auto method,auto,bool after){
        if(after&&(method=="sync"||method=="confirm_existing"||method=="reserve_records"||method=="record_write")){++mutations;}};
    EXPECT_EQ(publisher->inspect({},update::RootMetadataRead::read_only).outcome,StoreOutcome::loaded);EXPECT_EQ(mutations,0U);
}
TEST_F(RootJobPublication, DurableReadyJobReopensWithoutCreatingAnyReplacementInode) {
    const auto held=reserve();ASSERT_TRUE(held.reservation);const auto a=node(stage(true)),b=node(stage(false));restart_job();
    EXPECT_FALSE(held.reservation->valid());unsigned allocations=0;no_new_reservations(allocations);
    const auto recovered=reserve();ASSERT_EQ(recovered.outcome,StoreOutcome::loaded);ASSERT_TRUE(recovered.reservation);
    EXPECT_EQ(node(stage(true)),a);EXPECT_EQ(node(stage(false)),b);EXPECT_EQ(allocations,0U);
    ASSERT_EQ(publisher->publish(request).outcome,StoreOutcome::saved);EXPECT_EQ(allocations,0U);source_preserved();
}
class RootJobRenameFaults : public RootJobPublication,public ::testing::WithParamInterface<std::tuple<unsigned,bool>> {};
TEST_P(RootJobRenameFaults, EachMetadataRenameFaultRecoversOriginalStagingOrMainWithoutRecopy) {
        const auto [root,after]=GetParam();
        const auto held=reserve();ASSERT_TRUE(held.reservation);
        auto faults=root==0?context_faults:selection_faults;bool fired=false;
        faults->fault=[&](auto method,auto,bool past)->std::optional<FileError>{if(!fired&&method=="replace"&&past==after){fired=true;return FileError::io;}return {};};
        const auto result=publisher->publish(request);EXPECT_EQ(result.outcome,StoreOutcome::commit_indeterminate);ASSERT_TRUE(fired);EXPECT_FALSE(held.reservation->valid());
        restart_job();unsigned allocations=0,writes=0;no_new_reservations(allocations);
        selection_faults->observe=[&](auto method,auto,bool past){if(past&&method=="record_write"){++writes;}if(past&&(method=="reserve"||method=="reserve_records")){++allocations;}};
        ASSERT_TRUE(reserve().reservation);const auto saved=publisher->publish(request);EXPECT_TRUE(saved.outcome==StoreOutcome::saved||saved.outcome==StoreOutcome::loaded);
        EXPECT_EQ(allocations,0U);EXPECT_EQ(writes,0U);source_preserved();
}
INSTANTIATE_TEST_SUITE_P(BothRoots,RootJobRenameFaults,::testing::Combine(::testing::Values(0U,1U),::testing::Bool()));
TEST(RootJobPublicationFaults, RecordWriteFailuresPreserveBothAnchorsAndResumeCompletedWrites) {
    for(unsigned root=0;root<2;++root){for(const bool after:{false,true}){
        PublicationFixture base;base.publisher.reset();file_test::TempRoot jobs;{auto fs=file_test::files(jobs.path);}
        auto job_faults=std::make_shared<file_test::FaultControl>();base.context_faults->forward_record_operations=true;base.selection_faults->forward_record_operations=true;
        const auto make=[&]{base.publisher=std::make_unique<update::RootConfigPublisher>(
            std::make_unique<file_test::FaultFiles>(file_test::files(base.context_root.path),base.context_faults),
            std::make_unique<file_test::FaultFiles>(file_test::files(base.selection_root.path),base.selection_faults),
            std::make_unique<file_test::FaultFiles>(file_test::files(jobs.path),job_faults));};make();const auto id=identifier(70);
        ASSERT_TRUE(base.publisher->reserve_job(id,base.request).reservation);auto faults=root==0?base.context_faults:base.selection_faults;bool fired=false;
        faults->fault=[&](auto method,auto,bool past)->std::optional<FileError>{if(!fired&&method=="record_write"&&past==after){fired=true;return FileError::io;}return {};};
        EXPECT_EQ(base.publisher->publish(base.request).outcome,StoreOutcome::io_failed);ASSERT_TRUE(fired);base.unchanged();
        base.publisher.reset();base.context_faults->fault={};base.selection_faults->fault={};make();unsigned allocations=0;
        base.context_faults->observe=base.selection_faults->observe=[&](auto method,auto,bool past){if(past&&(method=="reserve"||method=="reserve_records")){++allocations;}};
        ASSERT_TRUE(base.publisher->reserve_job(id,base.request).reservation);EXPECT_EQ(base.publisher->publish(base.request).outcome,StoreOutcome::saved);EXPECT_EQ(allocations,0U);base.source_preserved();
    }}
}
class RootJobDirectoryCuts : public RootJobPublication,public ::testing::WithParamInterface<bool> {};
TEST_P(RootJobDirectoryCuts, ReadyManifestDirectoryPublicationCanRecoverBeforeOrAfterRename) {
    bool fired=false;job_faults->fault=[&](auto method,auto,bool after)->std::optional<FileError>{if(!fired&&method=="publish"&&after==GetParam()){fired=true;return FileError::io;}return {};};
    EXPECT_EQ(reserve().outcome,StoreOutcome::commit_indeterminate);ASSERT_TRUE(fired);unchanged();const auto a=node(stage(true)),b=node(stage(false));
    restart_job();unsigned allocations=0;no_new_reservations(allocations);ASSERT_TRUE(reserve().reservation);EXPECT_EQ(allocations,0U);
    EXPECT_EQ(node(stage(true)),a);EXPECT_EQ(node(stage(false)),b);EXPECT_EQ(publisher->publish(request).outcome,StoreOutcome::saved);source_preserved();
}
INSTANTIATE_TEST_SUITE_P(DirectoryRename,RootJobDirectoryCuts,::testing::Bool());
TEST_F(RootJobPublication, IncompleteManifestAndPartialRecordAreRetainedForExplicitRecovery) {
    job_faults->fault=[](auto method,auto,bool after)->std::optional<FileError>{if(method=="write"&&!after){return FileError::io;}return {};};
    EXPECT_EQ(reserve().outcome,StoreOutcome::io_failed);restart_job();EXPECT_EQ(reserve().outcome,StoreOutcome::recovery_required);
    EXPECT_EQ(publisher->publish(request).outcome,StoreOutcome::maintenance);unchanged();
    EXPECT_TRUE(std::filesystem::exists(job_root.path/("reservation-"+reservation_id+".next")));EXPECT_TRUE(std::filesystem::exists(stage(true)));
    reservation_id=identifier(71);ASSERT_TRUE(reserve().reservation);file_test::put(stage(true),"partial");restart_job();
    EXPECT_EQ(reserve().outcome,StoreOutcome::recovery_required);EXPECT_EQ(file_test::get(stage(true)),"partial");unchanged();
}
TEST_F(RootJobPublication, ForeignInodeCannotReplaceReservedCapacityEvenWithIdenticalBytes) {
    const auto held=reserve();ASSERT_TRUE(held.reservation);file_test::TempRoot retired;const auto bytes=file_test::get(stage(true));
    std::filesystem::rename(stage(true),retired.path/"original");file_test::put(stage(true),bytes);
    EXPECT_NE(publisher->publish(request).outcome,StoreOutcome::saved);EXPECT_FALSE(held.reservation->valid());unchanged();
}
class RootJobReadonlyFaults : public RootJobPublication,public ::testing::WithParamInterface<bool> {};
TEST_P(RootJobReadonlyFaults, ReadOnlyInspectionChecksConsumedInodeAndJobManifest) {
    const auto held=reserve();ASSERT_TRUE(held.reservation);ASSERT_EQ(publisher->publish(request).outcome,StoreOutcome::saved);
    file_test::TempRoot retired;const auto path=context_root.path/"install-context.json";const auto bytes=file_test::get(path);
    if(GetParam()){auto changed=nlohmann::json::parse(file_test::get(manifest()));changed["version"]=2;file_test::put(manifest(),changed.dump()+'\n');}
    else{std::filesystem::rename(path,retired.path/"original");file_test::put(path,bytes);}
    const auto inspected=publisher->inspect({},update::RootMetadataRead::read_only);EXPECT_NE(inspected.outcome,StoreOutcome::loaded);EXPECT_FALSE(held.reservation->valid());
}
INSTANTIATE_TEST_SUITE_P(ReadonlyChecks,RootJobReadonlyFaults,::testing::Bool());
TEST_F(RootJobPublication, QuotaAndBindingConflictsNeverAllocateAnUnboundedJobOrReuseAnAttempt) {
    for(unsigned i=0;i<4;++i){reservation_id=identifier(70+i);ASSERT_TRUE(reserve().reservation);}
    reservation_id=identifier(74);EXPECT_EQ(reserve().outcome,StoreOutcome::capacity);EXPECT_FALSE(std::filesystem::exists(stage(true)));unchanged();
    reservation_id=identifier(70);auto changed=request;changed.target.job_id=identifier(99);
    EXPECT_NE(publisher->reserve_job(reservation_id,changed).outcome,StoreOutcome::saved);unchanged();
}
TEST_F(RootJobPublication, LedgerUnknownVersionFieldsDuplicateKeysAndForgedScopeCannotResume) {
    ASSERT_TRUE(reserve().reservation);const auto original=file_test::get(manifest());
    for(unsigned fault=0;fault<6;++fault){publisher.reset();auto value=nlohmann::json::parse(original);std::string bad;
        if(fault==0){value["version"]=2;}else if(fault==1){value["unknown"]=true;}
        else if(fault==2){value["context_inventory"]["records"][0]["file"]["inode"]=1;}
        else if(fault==3){value["context_before_sha256"]=std::string(64,'f');}
        else if(fault==4){value["context_inventory"]["records"][0]["path"]="../escape";}
        if(fault==5){bad="{\"version\":1,"+original.substr(1);}else{bad=value.dump()+'\n';}
        file_test::put(manifest(),bad);make_job();EXPECT_FALSE(reserve().reservation);unchanged();
    }
    publisher.reset();file_test::put(manifest(),original);make_job();ASSERT_TRUE(reserve().reservation);EXPECT_EQ(publisher->publish(request).outcome,StoreOutcome::saved);
}
TEST_F(RootJobPublication, RootMetadataCasAndCancelledAdmissionInvalidateTheLiveReservation) {
    const auto held=reserve();ASSERT_TRUE(held.reservation);file_test::put(selection_root.path/"selection.json",*encode_config_branch_selections(initial_selection)+" ");
    EXPECT_EQ(publisher->publish(request).outcome,StoreOutcome::conflict);EXPECT_FALSE(held.reservation->valid());
    file_test::put(selection_root.path/"selection.json",*encode_config_branch_selections(initial_selection));restart_job();const auto next=reserve();ASSERT_TRUE(next.reservation);
    bool live=true;FileOperation op;op.admitted=[](const void* raw) noexcept{return *static_cast<const bool*>(raw);};op.admission_context=&live;
    context_faults->observe=[&](auto method,auto,bool after){if(method=="replace"&&after){live=false;}};
    EXPECT_EQ(publisher->publish(request,op).outcome,StoreOutcome::commit_indeterminate);EXPECT_FALSE(next.reservation->valid());
    restart_job();ASSERT_TRUE(reserve().reservation);EXPECT_EQ(publisher->publish(request).outcome,StoreOutcome::saved);source_preserved();
}
class RootJobProcessCuts : public RootJobPublication,public ::testing::WithParamInterface<unsigned> {};
TEST_P(RootJobProcessCuts, ActualProcessDeathAtReadySealAndContextRenameRecoversWithoutNewInodes) {
    const auto cut=GetParam();
    publisher.reset();const auto child=::fork();ASSERT_GE(child,0);
    if(child==0){try{make_job();
        job_faults->observe=[&](auto method,auto,bool after){if(cut==0&&method=="publish"&&after){::_exit(86);}};
        if(!reserve().reservation){::_exit(91);}
        context_faults->observe=[&](auto method,auto,bool after){if(after&&((cut==1&&method=="record_write")||(cut==2&&method=="replace"))){::_exit(86);}};
        (void)publisher->publish(request);::_exit(92);}catch(...){::_exit(93);}}
    int status{};ASSERT_EQ(::waitpid(child,&status,0),child);ASSERT_TRUE(WIFEXITED(status));ASSERT_EQ(WEXITSTATUS(status),86);
    make_job();unsigned allocations=0;no_new_reservations(allocations);const auto held=reserve();ASSERT_TRUE(held.reservation);
    const auto saved=publisher->publish(request);EXPECT_EQ(saved.outcome,StoreOutcome::saved);EXPECT_EQ(saved.resumed_context_only,cut==2);EXPECT_EQ(allocations,0U);source_preserved();
}
INSTANTIATE_TEST_SUITE_P(ProcessDeath,RootJobProcessCuts,::testing::Values(0U,1U,2U));
} // namespace
