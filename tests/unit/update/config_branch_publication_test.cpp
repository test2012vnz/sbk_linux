#include <sbk_edge/update/config_branch_publication.hpp>
#include <sbk_edge/update/root_job_broker.hpp>
#include "support/durable_test_support.hpp"
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <openssl/evp.h>
#include <algorithm>
#include <array>
#include <fcntl.h>
#include <future>
#include <limits>
#include <poll.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <thread>
#include <tuple>

namespace {
using namespace sbk::edge;
using namespace storage;
using file_test::identifier;
using platform::FileError;
using update::RootConfigPublicationPhase;
using namespace std::chrono_literals;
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
    void make_job(std::uint64_t floor=64U*1024U){publisher=std::make_unique<update::RootConfigPublisher>(
        std::make_unique<file_test::FaultFiles>(file_test::files(context_root.path),context_faults),
        std::make_unique<file_test::FaultFiles>(file_test::files(selection_root.path),selection_faults),
        std::make_unique<file_test::FaultFiles>(file_test::files(job_root.path),job_faults),floor);}
    void restart_job(){publisher.reset();for(const auto& faults:{context_faults,selection_faults,job_faults}){faults->fault={};faults->observe={};}make_job();}
    auto reserve(){return publisher->reserve_job(reservation_id,request);}
    auto manifest() const{return job_root.path/("reservation-"+reservation_id)/"manifest.json";}
    auto stage(bool context) const{return (context?context_root.path:selection_root.path)/((context?"install-":"selection-")+reservation_id+".tmp");}
    platform::FileNodeId node(const std::filesystem::path& path) const {struct stat info{};
        if(::stat(path.c_str(),&info)!=0){throw std::runtime_error("publication fixture node");}
        return {static_cast<std::uint64_t>(info.st_dev),static_cast<std::uint64_t>(info.st_ino)};}
    auto blocks(const std::filesystem::path& path) const {
        struct stat info{};
        if(::stat(path.c_str(),&info)!=0){throw std::runtime_error("publication fixture blocks");}
        return info.st_blocks;
    }
    void remove_extent(const std::filesystem::path& path) const {
        const auto size=std::filesystem::file_size(path);
        ASSERT_GT(size,0U);
        const int fd=::open(path.c_str(),O_WRONLY|O_CLOEXEC);
        ASSERT_GE(fd,0);
        const int result=::fallocate(fd,FALLOC_FL_PUNCH_HOLE|FALLOC_FL_KEEP_SIZE,0,static_cast<off_t>(size));
        const int closed=::close(fd);
        ASSERT_EQ(result,0);
        ASSERT_EQ(closed,0);
    }
    void no_new_reservations(unsigned& calls){context_faults->observe=selection_faults->observe=[&](auto method,auto,bool after){
        if(after&&(method=="reserve"||method=="reserve_records")){++calls;}};}
    void advance_fixture_slots(){
        auto selections=initial_selection;
        selections.revision=4;
        selections.slots.push_back(target());
        auto context=initial_context;
        context.revision=4;
        context.slots.clear();
        for(std::size_t index=0;index<selections.slots.size();++index){
            auto& slot=selections.slots[index];
            slot.install_generation=2+index;
            slot.install_operation_id=slot.job_id=identifier(80+static_cast<unsigned>(index));
            context.slots.push_back({slot.slot,slot.release_sha256,slot.install_generation,slot.install_operation_id,slot.job_id});
        }
        const auto next_context=encode_config_install_context(context);
        const auto next_selection=encode_config_branch_selections(selections);
        ASSERT_TRUE(next_context&&next_selection);
        file_test::put(context_root.path/"install-context.json",*next_context);
        file_test::put(selection_root.path/"selection.json",*next_selection);
    }
};

TEST_F(RootJobPublication, InventoryPinsManifestIdentityAcrossBothReads) {
    ASSERT_TRUE(reserve().reservation);
    const auto initial=publisher->inspect_jobs();
    ASSERT_EQ(initial.outcome,StoreOutcome::loaded);ASSERT_EQ(initial.jobs.size(),1U);
    const auto& binding=initial.jobs.front().retention_binding;
    ASSERT_TRUE(binding);
    EXPECT_EQ(binding->container,node(job_root.path));
    EXPECT_EQ(binding->container_lock,node(job_root.path/"owner.lock"));
    EXPECT_EQ(binding->reservation,node(manifest().parent_path()));
    EXPECT_EQ(binding->manifest,node(manifest()));
    const auto bytes=file_test::get(manifest());
    file_test::TempRoot moved;
    bool replaced{};
    job_faults->observe=[&](auto method,auto path,bool after) {
        if (!replaced && method=="read" && after && std::string_view(path).ends_with("/manifest.json")) {
            replaced=true;
            std::filesystem::rename(manifest(),moved.path/"manifest.json");
            file_test::put(manifest(),bytes);
        }
    };
    const auto raced=publisher->inspect_jobs();
    EXPECT_TRUE(replaced);
    ASSERT_EQ(raced.outcome,StoreOutcome::loaded);ASSERT_EQ(raced.jobs.size(),1U);
    EXPECT_FALSE(raced.jobs.front().retention_binding);
    job_faults->observe={};
    const auto replacement=publisher->inspect_jobs();
    ASSERT_EQ(replacement.outcome,StoreOutcome::loaded);ASSERT_EQ(replacement.jobs.size(),1U);
    const auto& new_binding=replacement.jobs.front().retention_binding;
    ASSERT_TRUE(new_binding);
    EXPECT_EQ(new_binding->manifest_sha256,binding->manifest_sha256);
    EXPECT_NE(new_binding->manifest,binding->manifest);
}

TEST_F(RootJobPublication, RetiresSupersededLedgerAcrossEachNamespaceCut) {
    struct Fixture final : RootJobPublication {
        using RootJobPublication::context_root;
        using RootJobPublication::publisher;
        using RootJobPublication::request;
        using RootJobPublication::selection_root;
        void TestBody() override {}
    };
    const std::array<std::string_view,3> cuts{"publish","unlink","rmdir"};
    for(const auto cut:cuts){
        SCOPED_TRACE(cut);
        Fixture fixture;
        ASSERT_TRUE(fixture.reserve().reservation);
        ASSERT_EQ(fixture.publisher->publish(fixture.request).phase,RootConfigPublicationPhase::complete);
        fixture.restart_job();
        const auto jobs=fixture.publisher->inspect_jobs();
        ASSERT_EQ(jobs.jobs.size(),1U);
        ASSERT_TRUE(jobs.jobs.front().retention_binding);
        const update::RootConfigJobRetirement decision{fixture.reservation_id,*fixture.request.target.job_id,1,
            *jobs.jobs.front().retention_binding};
        EXPECT_EQ(fixture.publisher->reclaim_retired(decision).outcome,StoreOutcome::maintenance);
        ASSERT_TRUE(std::filesystem::exists(fixture.manifest()));
        fixture.publisher.reset();
        fixture.advance_fixture_slots();
        const auto context=file_test::get(fixture.context_root.path/"install-context.json");
        const auto selection=file_test::get(fixture.selection_root.path/"selection.json");
        const auto worker=::fork();
        ASSERT_GE(worker,0);
        if(worker==0){
            fixture.job_faults->observe=[&](auto method,auto,bool after){
                if(after&&method==cut){::_exit(86);}
            };
            fixture.make_job();
            const auto result=fixture.publisher->reclaim_retired(decision);
            ::_exit(result.outcome==StoreOutcome::loaded?87:88);
        }
        int status{};
        ASSERT_EQ(::waitpid(worker,&status,0),worker);
        ASSERT_TRUE(WIFEXITED(status));
        ASSERT_EQ(WEXITSTATUS(status),86);
        fixture.make_job();
        if(cut!="rmdir"){
            const auto interrupted=fixture.publisher->inspect_jobs();
            ASSERT_EQ(interrupted.jobs.size(),1U);
            EXPECT_TRUE(interrupted.jobs.front().retiring);
            EXPECT_EQ(fixture.reserve().outcome,StoreOutcome::recovery_required);
        }
        EXPECT_EQ(fixture.publisher->reclaim_retired(decision).outcome,StoreOutcome::loaded);
        EXPECT_EQ(fixture.publisher->reclaim_retired(decision).outcome,StoreOutcome::loaded);
        EXPECT_TRUE(fixture.publisher->inspect_jobs().jobs.empty());
        EXPECT_EQ(file_test::get(fixture.context_root.path/"install-context.json"),context);
        EXPECT_EQ(file_test::get(fixture.selection_root.path/"selection.json"),selection);
    }
}

TEST_F(RootJobPublication, RetirementRefusesManifestReplacementWithTheSameBytes) {
    ASSERT_TRUE(reserve().reservation);
    const auto jobs=publisher->inspect_jobs();
    ASSERT_EQ(jobs.jobs.size(),1U);
    ASSERT_TRUE(jobs.jobs.front().retention_binding);
    const update::RootConfigJobRetirement decision{reservation_id,*request.target.job_id,1,*jobs.jobs.front().retention_binding};
    publisher.reset();
    advance_fixture_slots();
    file_test::TempRoot saved;
    const auto bytes=file_test::get(manifest());
    std::filesystem::rename(manifest(),saved.path/"old");
    file_test::put(manifest(),bytes);
    make_job();
    EXPECT_EQ(publisher->reclaim_retired(decision).outcome,StoreOutcome::recovery_required);
    EXPECT_EQ(file_test::get(manifest()),bytes);
}

class JobBrokerSockets {
public:
    explicit JobBrokerSockets(bool credentials=true) {
        if(::socketpair(AF_UNIX,SOCK_SEQPACKET|SOCK_CLOEXEC,0,ends_.data())<0){
            throw std::runtime_error("broker fixture socketpair");
        }
        const int enabled=1;
        if(credentials&&(::setsockopt(root(),SOL_SOCKET,SO_PASSCRED,&enabled,sizeof(enabled))<0||
                         ::setsockopt(manager(),SOL_SOCKET,SO_PASSCRED,&enabled,sizeof(enabled))<0)){
            close_root();
            close_manager();
            throw std::runtime_error("broker fixture credentials");
        }
    }
    ~JobBrokerSockets(){close_root();close_manager();}
    JobBrokerSockets(const JobBrokerSockets&)=delete;
    JobBrokerSockets& operator=(const JobBrokerSockets&)=delete;
    int root() const{return ends_[0];}
    int manager() const{return ends_[1];}
    void close_root(){close(ends_[0]);}
    void close_manager(){close(ends_[1]);}
private:
    static void close(int& fd){if(fd>=0){(void)::close(fd);fd=-1;}}
    std::array<int,2> ends_{};
};

using BrokerClock=std::chrono::steady_clock;
using BrokerError=update::RootJobBrokerError;

TEST(RootJobBrokerTransport, RejectsUnpreparedChannelAndExpiredRequest) {
    JobBrokerSockets sockets(false);
    const update::RootJobBrokerPeer root{::getpid(),0,0};
    EXPECT_EQ(update::request_root_job_lease(sockets.manager(),root,std::string(64,'a'),BrokerClock::now()+1s).error,
              BrokerError::invalid);
    EXPECT_EQ(update::request_root_job_lease(sockets.manager(),root,std::string(64,'a'),BrokerClock::now()-1s).error,
              BrokerError::expired);
}

TEST(RootJobBrokerTransport, RequestTimesOutWhenSupervisorPeerDoesNotReply) {
    JobBrokerSockets sockets;
    const update::RootJobBrokerPeer root{::getpid(),0,0};
    const auto result=update::request_root_job_lease(sockets.manager(),root,std::string(64,'a'),BrokerClock::now()+50ms);
    EXPECT_EQ(result.error,BrokerError::expired);
    EXPECT_FALSE(result.lease);
}

class RootJobBroker : public RootJobPublication {
protected:
    void SetUp() override {
        if(::getuid()!=0||::getgid()!=0||::geteuid()!=0||::getegid()!=0){
            GTEST_SKIP()<<"requires an isolated UID/GID 0 broker test";
        }
        auto reserved=reserve();
        ASSERT_TRUE(reserved.reservation);
        metadata=std::move(reserved.reservation);
        const auto& row=request.target;
        record_request={{identifier(71),*row.job_id,*row.install_operation_id,"A","B",row.release_sha256,
            row.reset_epoch,row.install_generation,row.reset_generation},{{"journal",4096}}};
        auto opened=store.create(record_request);
        ASSERT_TRUE(opened.ok());
        records=std::move(opened.session);
    }
    std::string_view plan() const {return request.target.prepared->plan_sha256;}
    update::RootJobBrokerPeer self() const {return {::getpid(),0,0};}
    file_test::TempRoot record_root;
    update::RootJobRecordStore store{file_test::files(record_root.path)};
    update::RootJobRecordRequest record_request;
    std::shared_ptr<const update::RootConfigReservation> metadata;
    std::shared_ptr<update::RootJobRecordSession> records;
};

TEST_F(RootJobBroker, WriterFailureDiagnosticsKeepScopePrivateAndNeverCreateALease) {
    class DiagnosticClock final : public update::UpdateClock {
    public:
        std::optional<update::ClockPair> now() const noexcept override {return update::ClockPair{1,1};}
    } clock;
    const update::UpdateWindow window{clock,{1,1},1001,5,{}};
    JobBrokerSockets sockets;
    update::RootBranchWriteScope scope;
    scope.actor_id="fixture-private-credential";
    testing::internal::CaptureStderr();
    const auto issuer=update::issue_root_branch_write_lease(sockets.root(),self(),*publisher,metadata,records,scope,{},window);
    const auto requester=update::request_root_branch_write_lease(sockets.manager(),self(),scope,BrokerClock::now()+1s);
    const auto diagnostic=testing::internal::GetCapturedStderr();
    EXPECT_EQ(issuer.error,BrokerError::invalid);EXPECT_FALSE(issuer.lease);
    EXPECT_EQ(requester.error,BrokerError::invalid);EXPECT_FALSE(requester.lease);
    EXPECT_NE(diagnostic.find("role=issuer stage=scope error=1"),std::string::npos);
    EXPECT_NE(diagnostic.find("role=requester stage=scope error=1"),std::string::npos);
    EXPECT_EQ(diagnostic.find(scope.actor_id),std::string::npos);
    EXPECT_EQ(std::count(diagnostic.begin(),diagnostic.end(),'\n'),2);
    EXPECT_LT(diagnostic.size(),1024U);
}

TEST_F(RootJobBroker, ReleaseRequesterReportsDisconnectExpiryAndCancellation) {
    const auto source=anchor().initial_version;
    const ConfigBranchForkPlan plan{identifier(4),identifier(5),"manager.config","single-root-to-branches-v1",
        std::string(64,'a'),anchor().branch_id,source,std::string(64,'b'),2,{},
        identifier(7),identifier(8),identifier(9),
        {{source.binding_id,source.revision,source.generation_id,identifier(16),std::string(64,'c'),std::string(64,'d')}}};
    const update::RootBranchWriteScope scope{update::RootBranchWrite::release_source,plan,identifier(20),identifier(21),
        identifier(22),initial_selection.registry_id,anchor().reset_epoch,plan.source_branch_id,1,1,source};
    for(const std::string_view expected:{"peer_event","lease_expired","cancelled"}){
        SCOPED_TRACE(expected);
        JobBrokerSockets sockets;
        std::stop_source stop;
        auto responder=std::async(std::launch::async,[&]{
            pollfd ready{sockets.root(),POLLIN,0};
            if(::poll(&ready,1,1000)!=1){return false;}
            std::array<char,104> frame{};
            if(::recv(sockets.root(),frame.data(),frame.size(),MSG_DONTWAIT)!=static_cast<ssize_t>(frame.size())){return false;}
            std::string reply(frame.begin(),frame.end());
            reply[7]='!';
            reply+=expected=="lease_expired"?"012c":"03e8";
            return ::send(sockets.root(),reply.data(),reply.size(),MSG_NOSIGNAL)==static_cast<ssize_t>(reply.size());
        });
        auto result=update::request_root_branch_write_lease(sockets.manager(),self(),scope,BrokerClock::now()+2s,stop.get_token());
        ASSERT_TRUE(responder.get());
        ASSERT_TRUE(result.lease);
        EXPECT_TRUE(result.lease->acknowledge_writer_attachment());
        std::array<char,104> attached{};
        EXPECT_EQ(::recv(sockets.root(),attached.data(),attached.size(),MSG_DONTWAIT),static_cast<ssize_t>(attached.size()));
        testing::internal::CaptureStderr();
        if(expected=="peer_event"){sockets.close_root();}
        if(expected=="cancelled"){stop.request_stop();}
        const auto until=BrokerClock::now()+600ms;
        while(result.lease->valid()&&BrokerClock::now()<until){std::this_thread::sleep_for(2ms);}
        EXPECT_FALSE(result.lease->check_connection());
        EXPECT_FALSE(result.lease->writer_attached());
        result.lease.reset();
        const auto log=testing::internal::GetCapturedStderr();
        EXPECT_NE(log.find("Root release broker role=requester"),std::string::npos);
        EXPECT_NE(log.find(std::string("reason=")+std::string(expected)),std::string::npos);
        EXPECT_EQ(log.find(scope.operation_id),std::string::npos);
        EXPECT_EQ(log.find(scope.trace_id),std::string::npos);
        EXPECT_LT(log.size(),1024U);
        unchanged();
    }
}

TEST_F(RootJobBroker, PendingReleasePreflightWithholdsReadyWhenInputsAreUnverified) {
    class FixedClock final : public update::UpdateClock {
    public:
        std::optional<update::ClockPair> now() const noexcept override {return update::ClockPair{1,1};}
    } clock;
    const update::UpdateWindow window{clock,{1,1},1001,5,{}};
    const auto source=anchor().initial_version;
    const auto& target=request.target;
    const ConfigBranchForkPlan plan{target.prepared->operation_id,*target.job_id,"manager.config","single-root-to-branches-v1",
        target.release_sha256,anchor().branch_id,source,std::string(64,'b'),2,{},target.branch_id,
        target.initial_version.store_id,target.initial_version.config_epoch,
        {{source.binding_id,source.revision,source.generation_id,target.initial_version.generation_id,std::string(64,'c'),std::string(64,'d')}}};
    const auto canonical=encode_config_branch_plan(plan);
    ASSERT_TRUE(canonical);
    std::array<unsigned char,32> hash{};
    unsigned length{};
    ASSERT_EQ(EVP_Digest(canonical->data(),canonical->size(),hash.data(),&length,EVP_sha256(),nullptr),1);
    ASSERT_EQ(length,hash.size());
    std::string digest;
    constexpr std::string_view digits="0123456789abcdef";
    for(const auto byte:hash){digest+=digits[byte>>4U];digest+=digits[byte&15U];}
    request.target.prepared->plan_sha256=digest;
    reservation_id=identifier(72);
    const auto reserved=reserve();
    ASSERT_TRUE(reserved.reservation);
    metadata=reserved.reservation;

    using Action=update::RootBranchWrite;
    for(const auto action:{Action::release_source,Action::hold_source}){
        JobBrokerSockets sockets;
        const auto deadline=BrokerClock::now()+1s;
        auto waiting=std::async(std::launch::async,[&]{return update::request_root_job_preflight(sockets.manager(),self(),deadline);});
        ASSERT_EQ(update::accept_root_job_preflight(sockets.root(),self(),deadline),BrokerError::none);
        const update::RootBranchWriteScope scope{action,plan,action==Action::release_source?identifier(20):plan.operation_id,
            identifier(21),identifier(22),initial_selection.registry_id,anchor().reset_epoch,plan.source_branch_id,1,1,source};
        testing::internal::CaptureStderr();
        const auto result=update::issue_root_branch_write_lease(sockets.root(),self(),*publisher,metadata,records,scope,{},window,
            update::RootBranchPreflight::release_ready_pending);
        const auto log=testing::internal::GetCapturedStderr();
        EXPECT_EQ(result.error,action==Action::release_source?BrokerError::denied:BrokerError::invalid);
        EXPECT_FALSE(result.lease);
        EXPECT_EQ(waiting.get(),BrokerError::disconnected);
        EXPECT_NE(log.find(action==Action::release_source?"stage=deadline":"stage=scope"),std::string::npos);
        unchanged();
    }
}

TEST_F(RootJobBroker, PreflightDoesNotConsumeTheShortLeaseDuringSlowVerification) {
    JobBrokerSockets sockets;
    const auto preflight_deadline=BrokerClock::now()+3s;
    auto issuer=std::async(std::launch::async,[&]{
        const auto accepted=update::accept_root_job_preflight(sockets.root(),self(),preflight_deadline);
        if(accepted!=BrokerError::none){return update::RootJobBrokerResult{accepted,{}};}
        std::this_thread::sleep_for(600ms); // Longer than the boot-proof lifetime.
        const auto ready=update::complete_root_job_preflight(sockets.root(),self(),preflight_deadline);
        if(ready!=BrokerError::none){return update::RootJobBrokerResult{ready,{}};}
        return update::issue_root_job_lease(sockets.root(),self(),*publisher,metadata,records,BrokerClock::now()+250ms);
    });
    ASSERT_EQ(update::request_root_job_preflight(sockets.manager(),self(),preflight_deadline),BrokerError::none);
    const auto started=BrokerClock::now();
    const auto manager=update::request_root_job_lease(sockets.manager(),self(),plan(),started+1s);
    const auto root=issuer.get();
    ASSERT_EQ(root.error,BrokerError::none);
    ASSERT_EQ(manager.error,BrokerError::none);
    ASSERT_TRUE(root.lease&&manager.lease);
    EXPECT_TRUE(manager.lease->permits(plan()));
    EXPECT_LE(manager.lease->deadline(),started+250ms);
    unchanged();
}

TEST_F(RootJobBroker, PreflightRejectsWrongPeerAndMalformedReadyFrame) {
    for(const bool wrong_pid:{true,false}){
        SCOPED_TRACE(wrong_pid);
        JobBrokerSockets sockets;
        auto expected=self();
        if(wrong_pid){++expected.pid;}
        auto responder=std::async(std::launch::async,[&]{
            std::array<char,8> frame{};
            if(::recv(sockets.root(),frame.data(),frame.size(),0)!=static_cast<ssize_t>(frame.size())){return false;}
            const std::string reply=wrong_pid?"SBKPRE1!":"SBKPRE0!";
            return ::send(sockets.root(),reply.data(),reply.size(),MSG_NOSIGNAL)==static_cast<ssize_t>(reply.size());
        });
        EXPECT_EQ(update::request_root_job_preflight(sockets.manager(),expected,BrokerClock::now()+1s),BrokerError::denied);
        EXPECT_TRUE(responder.get());
    }
    unchanged();
}

TEST_F(RootJobBroker, PreflightRemainsBoundedAndCancellationNeverGrantsALease) {
    {
        JobBrokerSockets sockets;
        EXPECT_EQ(update::request_root_job_preflight(sockets.manager(),self(),BrokerClock::now()+31s),BrokerError::expired);
        EXPECT_EQ(update::request_root_job_preflight(sockets.manager(),self(),BrokerClock::now()+20ms),BrokerError::expired);
    }
    {
        JobBrokerSockets sockets;
        std::stop_source stopped;stopped.request_stop();
        EXPECT_EQ(update::accept_root_job_preflight(sockets.root(),self(),BrokerClock::now()+1s,stopped.get_token()),BrokerError::expired);
    }
    {
        JobBrokerSockets sockets;
        // Readiness is not a lease and cannot relax the existing five-second cap.
        EXPECT_EQ(update::request_root_job_lease(sockets.manager(),self(),plan(),BrokerClock::now()+6s).error,BrokerError::expired);
    }
    unchanged();
}

TEST_F(RootJobBroker, HoldsBothRealReservationsAndRevokesManagerWhenRecordStoreStops) {
    JobBrokerSockets sockets;
    const auto deadline=BrokerClock::now()+3s;
    auto issuer=std::async(std::launch::async,[&]{
        return update::issue_root_job_lease(sockets.root(),self(),*publisher,metadata,records,deadline);
    });
    const auto manager=update::request_root_job_lease(sockets.manager(),self(),plan(),deadline);
    const auto root=issuer.get();
    ASSERT_EQ(root.error,BrokerError::none);
    ASSERT_EQ(manager.error,BrokerError::none);
    ASSERT_TRUE(root.lease&&manager.lease);
    EXPECT_TRUE(root.lease->permits(plan()));
    EXPECT_TRUE(manager.lease->permits(plan()));
    EXPECT_FALSE(manager.lease->permits(std::string(64,'b')));
    EXPECT_FALSE(metadata->metadata_complete());
    store.stop();
    EXPECT_FALSE(root.lease->valid());
    EXPECT_FALSE(root.lease->check_connection());
    const auto observe_until=BrokerClock::now()+500ms;
    while(manager.lease->valid()&&BrokerClock::now()<observe_until){std::this_thread::sleep_for(5ms);}
    EXPECT_FALSE(manager.lease->valid());
    unchanged();
}

TEST_F(RootJobBroker, DeniesOtherRecordScopeAndReplacedMetadataReservation) {
    file_test::TempRoot other_root;
    update::RootJobRecordStore other(file_test::files(other_root.path));
    auto wrong=record_request;
    ++wrong.scope.reset_generation;
    const auto unrelated=other.create(wrong);
    ASSERT_TRUE(unrelated.ok());
    {
        JobBrokerSockets sockets;
        const auto result=update::issue_root_job_lease(sockets.root(),self(),*publisher,metadata,
            unrelated.session,BrokerClock::now()+1s);
        EXPECT_EQ(result.error,BrokerError::denied);
    }
    const auto replaced=reserve();
    ASSERT_TRUE(replaced.reservation);
    EXPECT_FALSE(metadata->valid());
    JobBrokerSockets sockets;
    const auto result=update::issue_root_job_lease(sockets.root(),self(),*publisher,metadata,records,BrokerClock::now()+1s);
    EXPECT_EQ(result.error,BrokerError::denied);
    unchanged();
}

TEST_F(RootJobBroker, RejectsReplyOnWrongPidAndAuthenticPeerWithWrongChallenge) {
    for(const bool wrong_pid:{true,false}){
        SCOPED_TRACE(wrong_pid);
        JobBrokerSockets sockets;
        auto expected=self();
        if(wrong_pid){++expected.pid;}
        const auto deadline=BrokerClock::now()+2s;
        auto responder=std::async(std::launch::async,[&]{
            pollfd ready{sockets.root(),POLLIN,0};
            if(::poll(&ready,1,1000)!=1){return false;}
            std::array<char,104> frame{};
            if(::recv(sockets.root(),frame.data(),frame.size(),MSG_DONTWAIT)!=static_cast<ssize_t>(frame.size())){return false;}
            std::string reply(frame.begin(),frame.end());
            reply[7]='!';
            if(!wrong_pid){reply.back()=reply.back()=='0'?'1':'0';}
            reply+="0064";
            return ::send(sockets.root(),reply.data(),reply.size(),MSG_NOSIGNAL)==static_cast<ssize_t>(reply.size());
        });
        const auto result=update::request_root_job_lease(sockets.manager(),expected,plan(),deadline);
        ASSERT_TRUE(responder.get());
        EXPECT_EQ(result.error,BrokerError::denied);
        EXPECT_FALSE(result.lease);
    }
}

TEST_F(RootJobBroker, ActualManagerProcessExitRevokesRootLease) {
    JobBrokerSockets sockets;
    const auto root=self();
    const auto deadline=BrokerClock::now()+3s;
    const auto pid=::fork();
    ASSERT_GE(pid,0);
    if(pid==0){
        sockets.close_root();
        if(update::request_root_job_preflight(sockets.manager(),root,deadline)!=BrokerError::none){::_exit(2);}
        const auto manager=update::request_root_job_lease(sockets.manager(),root,plan(),deadline);
        // Exit without running the lease destructor to exercise kernel EOF.
        ::_exit(manager.lease&&manager.lease->permits(plan())?0:1);
    }
    sockets.close_manager();
    ASSERT_EQ(update::accept_root_job_preflight(sockets.root(),{pid,0,0},deadline),BrokerError::none);
    ASSERT_EQ(update::complete_root_job_preflight(sockets.root(),{pid,0,0},deadline),BrokerError::none);
    const auto result=update::issue_root_job_lease(sockets.root(),{pid,0,0},*publisher,metadata,records,deadline);
    int status{};
    ASSERT_EQ(::waitpid(pid,&status,0),pid);
    ASSERT_TRUE(WIFEXITED(status));
    ASSERT_EQ(WEXITSTATUS(status),0);
    ASSERT_TRUE(result.lease);
    const auto observe_until=BrokerClock::now()+500ms;
    while(result.lease->valid()&&BrokerClock::now()<observe_until){std::this_thread::sleep_for(5ms);}
    EXPECT_FALSE(result.lease->valid());
    unchanged();
}
TEST_F(RootJobPublication, RequiresDurableJobAndConsumesExactlyTheTwoReservedInodes) {
    EXPECT_EQ(publisher->publish(request).outcome,StoreOutcome::maintenance);unchanged();unsigned writes=0;
    context_faults->observe=selection_faults->observe=[&](auto method,auto,bool after){if(after&&method=="record_write"){++writes;}};
    const auto held=reserve();ASSERT_EQ(held.outcome,StoreOutcome::saved);ASSERT_TRUE(held.reservation);EXPECT_TRUE(held.reservation->valid());
    EXPECT_EQ(held.reservation->id(),reservation_id);EXPECT_EQ(held.reservation->request(),request);EXPECT_FALSE(held.reservation->metadata_complete());
    EXPECT_EQ(publisher->inspect({},update::RootMetadataRead::read_only).reservation,held.reservation);
    const auto a=node(stage(true)),b=node(stage(false));EXPECT_EQ(writes,0U);EXPECT_TRUE(std::filesystem::exists(manifest()));unchanged();
    const auto saved=publisher->publish(request);ASSERT_EQ(saved.outcome,StoreOutcome::saved);EXPECT_EQ(saved.reservation,held.reservation);EXPECT_EQ(writes,2U);
    EXPECT_EQ(node(context_root.path/"install-context.json"),a);EXPECT_EQ(node(selection_root.path/"selection.json"),b);
    EXPECT_FALSE(std::filesystem::exists(stage(true)));EXPECT_FALSE(std::filesystem::exists(stage(false)));
    EXPECT_TRUE(held.reservation->valid());EXPECT_TRUE(held.reservation->metadata_complete());source_preserved();
    const auto retry=publisher->publish(request);EXPECT_EQ(retry.outcome,StoreOutcome::loaded);EXPECT_EQ(retry.reservation,held.reservation);EXPECT_EQ(writes,2U);
    unsigned mutations=0;context_faults->observe=selection_faults->observe=job_faults->observe=[&](auto method,auto,bool after){
        if(after&&(method=="sync"||method=="confirm_existing"||method=="reserve_records"||method=="record_write")){++mutations;}};
    EXPECT_EQ(publisher->inspect({},update::RootMetadataRead::read_only).outcome,StoreOutcome::loaded);EXPECT_EQ(mutations,0U);
}
TEST_F(RootJobPublication, RetainedJobRequiresExactAdjacentHeadAndPinnedManifest) {
    const auto predecessor_id=reservation_id;
    const auto predecessor_manifest=manifest();
    ASSERT_TRUE(reserve().reservation);
    ASSERT_EQ(publisher->publish(request).outcome,StoreOutcome::saved);
    const auto predecessor_request=request;
    reservation_id=identifier(83);
    auto& next=request;
    next.source_slot="slot-b";
    ++next.context_revision;
    ++next.selection_revision;
    next.target={"slot-a",std::string(64,'d'),2,identifier(84),identifier(85),identifier(86),identifier(11),1,
        {identifier(87),"local",identifier(88),1,identifier(89)},ConfigBranchPreparedReference{identifier(90),std::string(64,'e')}};
    ASSERT_TRUE(reserve().reservation);
    ASSERT_EQ(publisher->publish(next).outcome,StoreOutcome::saved);
    restart_job();

    using update::RootConfigJobInventoryRow;
    const auto get_row=[](const auto& inventory,std::string_view id){
        const auto row=std::ranges::find(inventory.jobs,id,&RootConfigJobInventoryRow::reservation_id);
        return row==inventory.jobs.end()?RootConfigJobInventoryRow{}:*row;
    };
    const auto inventory=publisher->inspect_jobs();
    const auto head=get_row(inventory,reservation_id);
    const auto prior=get_row(inventory,predecessor_id);
    ASSERT_TRUE(head.retention_binding&&prior.retention_binding);
    EXPECT_EQ(publisher->read_committed_job(reservation_id),next);
    EXPECT_FALSE(publisher->read_committed_job(predecessor_id));
    EXPECT_EQ(publisher->read_retained_predecessor_job(head,prior),predecessor_request);
    EXPECT_FALSE(publisher->read_retained_predecessor_job(prior,head));
    EXPECT_FALSE(publisher->read_retained_predecessor_job(head,head));

    const auto current_context=file_test::get(context_root.path/"install-context.json");
    const auto current_selection=file_test::get(selection_root.path/"selection.json");
    storage::FileOperation work;
    work.deadline=BrokerClock::now()-1ms;
    EXPECT_FALSE(publisher->read_retained_predecessor_job(head,prior,work));
    std::stop_source stop;
    stop.request_stop();
    work.deadline=BrokerClock::now()+1s;
    work.stop=stop.get_token();
    EXPECT_FALSE(publisher->read_retained_predecessor_job(head,prior,work));
    work.stop={};
    work.admitted=[](const void*) noexcept{return false;};
    EXPECT_FALSE(publisher->read_retained_predecessor_job(head,prior,work));

    const auto head_bytes=file_test::get(manifest());
    for(const std::string_view field:{"context_before_sha256","selection_before_sha256"}){
        auto modified=nlohmann::json::parse(head_bytes);
        auto digest=modified.at(field).get<std::string>();
        digest.front()=digest.front()=='a'?'b':'a';
        modified[field]=digest;
        file_test::put(manifest(),modified.dump()+'\n');
        const auto observed=get_row(publisher->inspect_jobs(),reservation_id);
        ASSERT_EQ(observed.observed_phase,update::RootConfigJobPhase::committed);
        EXPECT_FALSE(publisher->read_retained_predecessor_job(observed,prior));
    }
    file_test::put(manifest(),head_bytes);
    for(const auto* suffix:{".next",".retiring"}){
        const std::filesystem::path directory=predecessor_manifest.parent_path();
        const std::filesystem::path changed=directory.string()+suffix;
        std::filesystem::rename(directory,changed);
        EXPECT_FALSE(publisher->read_retained_predecessor_job(head,prior));
        std::filesystem::rename(changed,directory);
    }
    file_test::TempRoot backup;
    const auto predecessor_bytes=file_test::get(predecessor_manifest);
    std::filesystem::rename(predecessor_manifest,backup.path/"manifest.json");
    file_test::put(predecessor_manifest,predecessor_bytes);
    EXPECT_FALSE(publisher->read_retained_predecessor_job(head,prior));
    EXPECT_EQ(file_test::get(context_root.path/"install-context.json"),current_context);
    EXPECT_EQ(file_test::get(selection_root.path/"selection.json"),current_selection);
}
TEST_F(RootJobPublication, AbandonmentHistoryRequiresAnUnbrokenChainToActiveMetadata) {
    std::vector<update::RootConfigPublicationRequest> installed;
    const auto first=manifest();
    std::filesystem::path second;
    storage::FileOperation work{BrokerClock::now()+5s,{}};
    for(unsigned generation=1;generation<=4;++generation){
        if(generation>1){
            const auto base=1000+generation*20;
            reservation_id=identifier(base);
            request.source_slot=generation%2==0?"slot-b":"slot-a";
            ++request.context_revision;
            ++request.selection_revision;
            request.target={generation%2==0?"slot-a":"slot-b",std::string(64,static_cast<char>('a'+generation)),
                generation,identifier(base+1),identifier(base+2),identifier(base+3),identifier(11),1,
                {identifier(base+4),"local",identifier(base+5),1,identifier(base+6)},
                ConfigBranchPreparedReference{identifier(base+7),std::string(64,'e')}};
        }
        ASSERT_TRUE(reserve().reservation);
        if(generation==4){break;}
        if(generation==2){second=manifest();}
        ASSERT_EQ(publisher->publish(request).outcome,StoreOutcome::saved);
        installed.push_back(request);
    }
    const auto unused_path=manifest().parent_path();
    restart_job();
    const auto verify=[&]{return publisher->read_committed_history(reservation_id,work);};
    const auto expected=std::make_optional(installed);
    ASSERT_EQ(verify(),expected);
    EXPECT_FALSE(publisher->read_committed_history({},work));
    std::stop_source stopped;
    stopped.request_stop();
    EXPECT_FALSE(publisher->read_committed_history(reservation_id,{work.deadline,stopped.get_token()}));

    const auto old=file_test::get(second);
    auto replaced=nlohmann::json::parse(old);
    replaced["selection_before_sha256"]=std::string(64,'0');
    file_test::put(second,replaced.dump()+'\n');
    EXPECT_FALSE(verify());
    file_test::put(second,old);
    EXPECT_EQ(verify(),expected);

    file_test::TempRoot aside;
    std::filesystem::rename(second.parent_path(),aside.path/"middle");
    EXPECT_FALSE(verify());
    std::filesystem::rename(aside.path/"middle",second.parent_path());
    const auto pending=unused_path.string()+".next";
    std::filesystem::rename(unused_path,pending);
    EXPECT_FALSE(verify());
    std::filesystem::rename(pending,unused_path);
    const auto retiring=unused_path.string()+".retiring";
    std::filesystem::rename(unused_path,retiring);
    EXPECT_EQ(verify(),expected);
    EXPECT_FALSE(publisher->read_committed_history({},work));
    std::filesystem::rename(retiring,unused_path);
    EXPECT_TRUE(std::filesystem::exists(first));
}
TEST_F(RootJobPublication, OpenJobRebindsFinalizedLedgerWithoutCreatingOrPromotingIt) {
    const auto open=[&]{return publisher->open_job(reservation_id);};
    const auto committed=manifest().parent_path();
    const auto pending=committed.string()+".next";
    EXPECT_EQ(open().outcome,StoreOutcome::not_initialized);
    EXPECT_FALSE(std::filesystem::exists(committed));
    EXPECT_FALSE(std::filesystem::exists(pending));
    EXPECT_FALSE(std::filesystem::exists(stage(true)));
    EXPECT_FALSE(std::filesystem::exists(stage(false)));
    unchanged();

    const auto reserved=reserve();
    ASSERT_TRUE(reserved.reservation);
    const auto context_node=node(stage(true)),selection_node=node(stage(false));
    restart_job();
    EXPECT_FALSE(reserved.reservation->valid());
    std::filesystem::rename(committed,pending);
    EXPECT_EQ(open().outcome,StoreOutcome::recovery_required);
    EXPECT_FALSE(std::filesystem::exists(committed));
    EXPECT_TRUE(std::filesystem::exists(pending));
    unchanged();
    std::filesystem::rename(pending,committed);

    const auto reopened=open();
    ASSERT_EQ(reopened.outcome,StoreOutcome::loaded);
    ASSERT_TRUE(reopened.reservation);
    EXPECT_EQ(reopened.reservation->request(),request);
    EXPECT_EQ(publisher->inspect({},update::RootMetadataRead::read_only).reservation,reopened.reservation);
    EXPECT_EQ(publisher->publish(request).outcome,StoreOutcome::saved);
    EXPECT_EQ(node(context_root.path/"install-context.json"),context_node);
    EXPECT_EQ(node(selection_root.path/"selection.json"),selection_node);
    restart_job();
    const auto complete=open();
    ASSERT_EQ(complete.outcome,StoreOutcome::loaded);
    ASSERT_TRUE(complete.reservation);
    EXPECT_TRUE(complete.reservation->metadata_complete());
}
TEST_F(RootJobPublication, ReadCommittedJobChecksBothOriginalInodesWithoutTheNewWorkFloor) {
    const auto read=[&]{return publisher->read_committed_job(reservation_id);};
    EXPECT_FALSE(read());
    ASSERT_TRUE(reserve().reservation);
    EXPECT_FALSE(read());
    ASSERT_EQ(publisher->publish(request).outcome,StoreOutcome::saved);
    restart_job();
    unsigned mutations=0;
    for(const auto& faults:{context_faults,selection_faults,job_faults}){
        faults->fault=[](auto method,auto,bool after)->std::optional<FileError>{
            if(method=="space"&&!after){return FileError::no_space;}
            return {};
        };
        faults->observe=[&](auto method,auto,bool after){
            if(after&&(method=="sync"||method=="confirm_existing"||method=="reserve_records"||method=="record_write")){++mutations;}
        };
    }
    EXPECT_EQ(read(),std::optional(request));
    EXPECT_EQ(publisher->open_job(reservation_id).outcome,StoreOutcome::capacity);
    const auto selection=selection_root.path/"selection.json";
    const file_test::TempRoot backup;
    const auto original=backup.path/"selection-original";
    std::filesystem::rename(selection,original);
    file_test::put(selection,file_test::get(original));
    EXPECT_FALSE(read());
    std::filesystem::rename(original,selection);
    EXPECT_EQ(read(),std::optional(request));
    std::filesystem::create_directory(manifest().parent_path().string()+".next");
    EXPECT_FALSE(read());
    EXPECT_EQ(mutations,0U);
}
TEST_F(RootJobPublication, UnavailableFloorStopsInitialReservationBeforeCreatingJobOrStages) {
    publisher.reset();
    make_job(std::numeric_limits<std::uint64_t>::max());
    const auto result=reserve();
    EXPECT_EQ(result.outcome,StoreOutcome::capacity);
    EXPECT_EQ(result.file_error,FileError::no_space);
    EXPECT_FALSE(result.reservation);
    EXPECT_FALSE(std::filesystem::exists(manifest().parent_path()));
    EXPECT_FALSE(std::filesystem::exists(manifest().parent_path().string()+".next"));
    EXPECT_FALSE(std::filesystem::exists(stage(true)));
    EXPECT_FALSE(std::filesystem::exists(stage(false)));
    unchanged();
}
TEST_F(RootJobPublication, LostFloorOnAnyRootRevokesCompletedReservation) {
    const auto reserved=reserve();
    ASSERT_TRUE(reserved.reservation);
    ASSERT_EQ(publisher->publish(request).outcome,StoreOutcome::saved);
    const auto ledger=file_test::get(manifest());
    const auto context_node=node(context_root.path/"install-context.json");
    const auto selection_node=node(selection_root.path/"selection.json");
    for(const auto& faults:{context_faults,selection_faults,job_faults}){
        const auto reopened=reserve();
        ASSERT_EQ(reopened.outcome,StoreOutcome::loaded);
        ASSERT_TRUE(reopened.reservation);
        ASSERT_TRUE(reopened.reservation->metadata_complete());
        faults->fault=[](auto method,auto,bool after)->std::optional<FileError>{
            return method=="space"&&!after?std::optional{FileError::no_space}:std::nullopt;
        };
        const auto inspected=publisher->inspect({},update::RootMetadataRead::read_only);
        EXPECT_EQ(inspected.outcome,StoreOutcome::capacity);
        EXPECT_EQ(inspected.file_error,FileError::no_space);
        EXPECT_FALSE(inspected.reservation);
        EXPECT_FALSE(reopened.reservation->valid());
        EXPECT_EQ(reserve().outcome,StoreOutcome::capacity);
        faults->fault={};
        EXPECT_EQ(file_test::get(manifest()),ledger);
        EXPECT_EQ(node(context_root.path/"install-context.json"),context_node);
        EXPECT_EQ(node(selection_root.path/"selection.json"),selection_node);
    }
}
TEST_F(RootJobPublication, DurableReadyJobReopensWithoutCreatingAnyReplacementInode) {
    const auto held=reserve();ASSERT_TRUE(held.reservation);const auto a=node(stage(true)),b=node(stage(false));restart_job();
    EXPECT_FALSE(held.reservation->valid());unsigned allocations=0;no_new_reservations(allocations);
    const auto recovered=reserve();ASSERT_EQ(recovered.outcome,StoreOutcome::loaded);ASSERT_TRUE(recovered.reservation);
    EXPECT_EQ(node(stage(true)),a);EXPECT_EQ(node(stage(false)),b);EXPECT_EQ(allocations,0U);
    ASSERT_EQ(publisher->publish(request).outcome,StoreOutcome::saved);EXPECT_EQ(allocations,0U);source_preserved();
}
TEST_F(RootJobPublication, ReadOnlyInspectionInvalidatesReservationIfAnUnusedExtentIsLost) {
    const auto held=reserve();
    ASSERT_TRUE(held.reservation);
    const auto reserved=stage(true);
    const auto bytes=file_test::get(reserved);
    const auto original=node(reserved);
    ASSERT_GT(blocks(reserved),0);
    ASSERT_NO_FATAL_FAILURE(remove_extent(reserved));
    const auto remaining=blocks(reserved);
    EXPECT_NE(publisher->inspect({},update::RootMetadataRead::read_only).outcome,StoreOutcome::loaded);
    EXPECT_FALSE(held.reservation->valid());
    EXPECT_EQ(node(reserved),original);
    EXPECT_EQ(file_test::get(reserved),bytes);
    EXPECT_EQ(blocks(reserved),remaining);
    unchanged();
}
TEST_F(RootJobPublication, ReopenDoesNotRecreateLostMetadataCapacity) {
    ASSERT_TRUE(reserve().reservation);
    const auto reserved=stage(false);
    const auto original=node(reserved);
    const auto ledger=file_test::get(manifest());
    ASSERT_NO_FATAL_FAILURE(remove_extent(reserved));
    const auto remaining=blocks(reserved);
    restart_job();
    EXPECT_FALSE(reserve().reservation);
    EXPECT_EQ(publisher->publish(request).outcome,StoreOutcome::maintenance);
    EXPECT_EQ(node(reserved),original);
    EXPECT_EQ(blocks(reserved),remaining);
    EXPECT_EQ(file_test::get(manifest()),ledger);
    unchanged();
}
TEST_F(RootJobPublication, ReadyManifestDoesNotMintReservationAfterCapacityLoss) {
    job_faults->observe=[&](auto method,auto,bool after){
        if(method=="publish"&&after){remove_extent(stage(false));}
    };
    const auto held=reserve();
    EXPECT_EQ(held.outcome,StoreOutcome::commit_indeterminate);
    EXPECT_FALSE(held.reservation);
    EXPECT_TRUE(std::filesystem::exists(manifest()));
    unchanged();
}
class RootJobRenameFaults : public RootJobPublication,public ::testing::WithParamInterface<std::tuple<unsigned,bool>> {};
TEST_P(RootJobRenameFaults, EachMetadataRenameFaultRecoversOriginalStagingOrMainWithoutRecopy) {
        const auto [root,after]=GetParam();
        const auto held=reserve();ASSERT_TRUE(held.reservation);
        auto faults=root==0?context_faults:selection_faults;bool fired=false;
        faults->fault=[&](auto method,auto,bool past)->std::optional<FileError>{if(!fired&&method=="replace"&&past==after){fired=true;return FileError::io;}return {};};
        const auto result=publisher->publish(request);EXPECT_EQ(result.outcome,StoreOutcome::commit_indeterminate);ASSERT_TRUE(fired);EXPECT_FALSE(held.reservation->valid());
        restart_job();unsigned allocations=0,writes=0;no_new_reservations(allocations);
        const auto phase=!after&&root==0?update::RootConfigJobPhase::reserved:
            after&&root==1?update::RootConfigJobPhase::committed:update::RootConfigJobPhase::context_published;
        const auto observed=publisher->read_job_state(reservation_id);
        ASSERT_TRUE(observed);EXPECT_EQ(observed->phase,phase);EXPECT_EQ(observed->request,request);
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
