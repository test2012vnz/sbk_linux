#include <sbk_edge/manager/config_branch_files.hpp>
#include <sbk_edge/manager/config_branch_startup.hpp>
#include <sbk_edge/storage/config_reset.hpp>
#include <sbk_edge/update/config_branch_abandonment.hpp>
#include <sbk_edge/update/horus_root_install.hpp>
#include "support/durable_test_support.hpp"
#include <gtest/gtest.h>
#include <array>
#include <memory>
#include <nlohmann/json.hpp>
#include <openssl/evp.h>
#include <vector>
#include <sys/wait.h>

namespace {
using namespace sbk::edge;
using namespace manager;
using platform::FileError;
TEST(BranchDirectories, ActualFactoryOwnsContainerAndEnforcesCountAndChildLocks) {
    file_test::TempRoot root;auto factory=make_config_branch_directory_factory(file_test::files(root.path),2);
    EXPECT_EQ(platform::linux::open_existing_durable_files(root.path).error,FileError::locked);
    auto first=factory->open(file_test::identifier(1),BranchFilesMode::create);ASSERT_EQ(first.error,FileError::none);ASSERT_TRUE(first.files);
    ASSERT_TRUE(first.files->write_new("value","actual child").ok());
    EXPECT_EQ(factory->open(file_test::identifier(1),BranchFilesMode::existing).error,FileError::locked);
    auto second=factory->open(file_test::identifier(2),BranchFilesMode::create);ASSERT_EQ(second.error,FileError::none);
    EXPECT_EQ(factory->open(file_test::identifier(3),BranchFilesMode::create).error,FileError::limit);
    EXPECT_FALSE(std::filesystem::exists(root.path/file_test::identifier(3)));
    EXPECT_EQ(factory->open(file_test::identifier(1),BranchFilesMode::create).error,FileError::exists);
    first.files.reset();auto existing=factory->open(file_test::identifier(1),BranchFilesMode::existing);
    ASSERT_EQ(existing.error,FileError::none);EXPECT_EQ(existing.files->read("value",32).bytes,"actual child");
    factory.reset();EXPECT_TRUE(existing.files->check_root().ok());EXPECT_TRUE(platform::linux::open_existing_durable_files(root.path).ok());
}
TEST(BranchDirectories, InvalidIdAndUnexpectedNamespaceNeverCreateOrFollowPaths) {
    file_test::TempRoot root,outside;auto factory=make_config_branch_directory_factory(file_test::files(root.path));
    const std::array<std::string,6> invalid{"../outside", "/absolute", "owner.lock", std::string(32,'0'),std::string(32,'A'),std::string(31,'a')};
    for(const auto& id:invalid) {
        EXPECT_EQ(factory->open(id,BranchFilesMode::create).error,FileError::invalid_path)<<id;
    }
    file_test::put(root.path/"unexpected","x");EXPECT_EQ(factory->open(file_test::identifier(1),BranchFilesMode::create).error,FileError::unsafe);
    std::filesystem::remove(root.path/"unexpected");
    std::filesystem::create_directory_symlink(outside.path,root.path/file_test::identifier(2));
    EXPECT_EQ(factory->open(file_test::identifier(2),BranchFilesMode::existing).error,FileError::unsafe);EXPECT_TRUE(std::filesystem::is_empty(outside.path));
    EXPECT_FALSE(std::filesystem::exists(root.path/file_test::identifier(1)));
}
TEST(BranchDirectories, MissingLockAndOrphanConsumeSpaceWithoutImplicitRepairOrGc) {
    file_test::TempRoot root;auto factory=make_config_branch_directory_factory(file_test::files(root.path),2);
    auto first=factory->open(file_test::identifier(1),BranchFilesMode::create);ASSERT_EQ(first.error,FileError::none);first.files.reset();
    const auto lock=root.path/file_test::identifier(1)/"owner.lock";ASSERT_TRUE(std::filesystem::remove(lock));
    EXPECT_EQ(factory->open(file_test::identifier(1),BranchFilesMode::existing).error,FileError::missing);EXPECT_FALSE(std::filesystem::exists(lock));
    const auto orphan=root.path/file_test::identifier(2);std::filesystem::create_directory(orphan);ASSERT_EQ(::chmod(orphan.c_str(),0700),0);
    EXPECT_EQ(factory->open(file_test::identifier(2),BranchFilesMode::existing).error,FileError::missing);EXPECT_TRUE(std::filesystem::is_empty(orphan));
    EXPECT_EQ(factory->open(file_test::identifier(3),BranchFilesMode::create).error,FileError::limit);
    EXPECT_EQ(factory->open(file_test::identifier(2),BranchFilesMode::create).error,FileError::exists);
}
TEST(BranchDirectories, ReplacedContainerCannotRedirectCreateIntoAnotherRoot) {
    file_test::TempRoot parent;const auto path=parent.path/"container";std::filesystem::create_directory(path);ASSERT_EQ(::chmod(path.c_str(),0700),0);
    auto factory=make_config_branch_directory_factory(file_test::files(path));std::filesystem::rename(path,parent.path/"old");
    std::filesystem::create_directory(path);ASSERT_EQ(::chmod(path.c_str(),0700),0);
    EXPECT_EQ(factory->open(file_test::identifier(1),BranchFilesMode::create).error,FileError::unsafe);
    EXPECT_TRUE(std::filesystem::is_empty(path));EXPECT_FALSE(std::filesystem::exists(parent.path/"old"/file_test::identifier(1)));
}
TEST(BranchDirectories, BadCapacityIsRejectedAndFailureAfterChildCreateIsNotSuccess) {
    file_test::TempRoot root,over;
    EXPECT_THROW((void)make_config_branch_directory_factory(file_test::files(root.path),0),std::invalid_argument);
    EXPECT_THROW((void)make_config_branch_directory_factory(file_test::files(over.path),config_branch_directory_hard_limit+1),std::invalid_argument);
    auto faults=std::make_shared<file_test::FaultControl>();auto factory=make_config_branch_directory_factory(
        std::make_unique<file_test::FaultFiles>(file_test::files(root.path),faults));
    faults->fault=[](auto method,auto,bool after)->std::optional<FileError>{if(method=="open_new_root"&&after){return FileError::io;}return {};};
    const auto failed=factory->open(file_test::identifier(1),BranchFilesMode::create);EXPECT_EQ(failed.error,FileError::io);EXPECT_FALSE(failed.files);
    EXPECT_TRUE(std::filesystem::is_regular_file(root.path/file_test::identifier(1)/"owner.lock"));faults->fault={};
    auto existing=factory->open(file_test::identifier(1),BranchFilesMode::existing);ASSERT_EQ(existing.error,FileError::none);ASSERT_TRUE(existing.files);
    const auto entries=existing.files->list("",2);ASSERT_TRUE(entries.ok());ASSERT_EQ(entries.entries.size(),1U);EXPECT_EQ(entries.entries[0].name,"owner.lock");
}
TEST(BranchDirectories, BoundRetirementRefusesAReplacementOrAStillLockedBranch) {
    const auto id=file_test::identifier(20);
    file_test::TempRoot root,saved;
    auto factory=make_config_branch_directory_factory(file_test::files(root.path),2);
    auto branch=factory->open(id,BranchFilesMode::create);
    ASSERT_TRUE(branch.files);
    ASSERT_TRUE(branch.files->write_new("value","saved data").ok());
    const auto measured=factory->measure_retirement(id,*branch.files);
    ASSERT_EQ(measured.error,FileError::none);
    const storage::ConfigBranchRollover plan{std::string(64,'a'),std::string(64,'b'),
        measured.container,measured.container_lock,{measured.branch}};
    EXPECT_EQ(factory->reclaim_retired(plan,measured.branch,{}).error,FileError::locked);
    branch.files.reset();
    const auto original=root.path/id;
    std::filesystem::rename(original,saved.path/"original");
    auto replacement=factory->open(id,BranchFilesMode::create);
    ASSERT_TRUE(replacement.files);
    ASSERT_TRUE(replacement.files->write_new("value","saved data").ok());
    replacement.files.reset();
    EXPECT_EQ(factory->reclaim_retired(plan,measured.branch,{}).error,FileError::unsafe);
    EXPECT_EQ(file_test::get(original/"value"),"saved data");
    std::filesystem::rename(original,saved.path/"replacement");
    std::filesystem::rename(saved.path/"original",original);
    EXPECT_TRUE(factory->reclaim_retired(plan,measured.branch,{}).ok());
    EXPECT_TRUE(factory->reclaim_retired(plan,measured.branch,{}).ok());
    EXPECT_FALSE(std::filesystem::exists(original));
    EXPECT_EQ(file_test::get(saved.path/"replacement/value"),"saved data");
}

class RolloverBoot final : public ConfigBranchBootAuthority {
public:
    explicit RolloverBoot(ConfigBranchBootIdentity identity):ConfigBranchBootAuthority(std::move(identity)) {}
    bool valid() const noexcept override { return true; }
};

// Native fixture for the Root-owned boot/journal/archive/reader observation.
// The live metadata ledger and record inventory still come from their owners.
class NativeAbandonmentSources final : public update::BranchAbandonmentSources {
public:
    static constexpr std::array names{"boot","journal","last-good","archive","staging","leases","readers"};
    explicit NativeAbandonmentSources(std::unique_ptr<platform::DurableFiles> fs):fs_(std::move(fs)){}
    bool allow{true};
    bool live() const noexcept override{return allow;}
    std::optional<std::string> verify_unstarted(const storage::ConfigBranchForkPlan& plan,
        const update::RootConfigPublicationResult& metadata,storage::FileOperation op) override {
        if(!fs_->check_root().ok()||op.stop.stop_requested()||!live()){return {};}
        const auto terminal=fs_->read("cancelled",96);
        if(!terminal.ok()||terminal.bytes!=plan.job_id+plan.operation_id){return {};}
        std::string bytes=terminal.bytes+metadata.selection->sha256();
        for(const auto* name:names){
            const auto fact=fs_->read(name,256);
            if(!fact.ok()||fact.bytes!="closed"){return {};}
            bytes+=std::string(name)+":"+fact.bytes;
        }
        std::array<unsigned char,32> digest{};unsigned size{};
        if(EVP_Digest(bytes.data(),bytes.size(),digest.data(),&size,EVP_sha256(),nullptr)!=1||size!=digest.size()){return {};}
        std::string out;
        for(auto byte:digest){constexpr std::string_view hex="0123456789abcdef";out+=hex[byte>>4U];out+=hex[byte&15U];}
        return out;
    }
    std::optional<std::string> verify_pre_effect(const storage::ConfigBranchForkPlan& plan,
        const update::RootConfigPublicationResult& metadata,const update::BranchPreEffectRequest& request,
        storage::FileOperation op) override {
        if(request.records.scope.job_id!=plan.job_id){return {};}
        return verify_unstarted(plan,metadata,op);
    }
private:
    std::unique_ptr<platform::DurableFiles> fs_;
};
class BranchAbandonment : public ::testing::Test {
protected:
    using Outcome=storage::StoreOutcome;
    using Clock=std::chrono::steady_clock;
    file_test::TempRoot branches,registry_files,sidecar,source_files,context_files,selection_files,ledgers,records,observations,foreign;
    std::shared_ptr<file_test::FaultControl> registry_faults=std::make_shared<file_test::FaultControl>();
    std::shared_ptr<file_test::FaultControl> sidecar_faults=std::make_shared<file_test::FaultControl>();
    std::shared_ptr<file_test::FaultControl> branch_faults=std::make_shared<file_test::FaultControl>();
    std::shared_ptr<file_test::FaultControl> context_faults=std::make_shared<file_test::FaultControl>();
    std::shared_ptr<file_test::FaultControl> selection_faults=std::make_shared<file_test::FaultControl>();
    std::shared_ptr<file_test::FaultControl> ledger_faults=std::make_shared<file_test::FaultControl>();
    std::shared_ptr<file_test::FaultControl> record_faults=std::make_shared<file_test::FaultControl>();
    std::unique_ptr<storage::FileConfigStore> source;
    std::shared_ptr<storage::BranchAbandonmentIndex> index;
    std::unique_ptr<update::RootConfigPublisher> publisher;
    std::unique_ptr<update::RootJobRecordStore> root_records;
    std::unique_ptr<NativeAbandonmentSources> inputs;
    std::unique_ptr<update::RootBranchAbandonment> root;
    std::unique_ptr<ConfigBranchPrepare> manager;
    storage::ConfigBranchRegistryState initial;
    storage::ChangeContext change{file_test::identifier(501),storage::ChangeSource::service,file_test::identifier(502)};
    std::string context_bytes,selection_bytes;
    static std::string id(unsigned i){return file_test::identifier(i);}
    storage::FileOperation operation(){return {Clock::now()+std::chrono::seconds(4),{}};}
    std::unique_ptr<storage::ConfigBranchRegistry> registry(){
        return std::make_unique<storage::ConfigBranchRegistry>(
            std::make_unique<file_test::FaultFiles>(file_test::files(registry_files.path),registry_faults),nullptr,index);
    }
    void SetUp() override{
        source=std::make_unique<storage::FileConfigStore>(file_test::files(source_files.path));
        ASSERT_EQ(source->initialize_audited("local",id(1),id(2),{std::string(64,'a'),
            {{"site.json","lab.site","1","{\"value\":1}"}}},id(3),change).outcome,Outcome::saved);
        initial={id(100),id(101),id(40),source->current()->version,1,{},{}};
        const storage::ConfigBranchSlotSelection a{"slot-a",std::string(64,'a'),0,{},{},initial.source_branch_id,
            initial.reset_epoch,1,initial.source,{}};
        const storage::ConfigBranchSlotSelection b{"slot-b",std::string(64,'c'),0,{},{},id(41),
            initial.reset_epoch,1,{id(6),"local",id(7),1,id(8)},{}};
        context_bytes=*storage::encode_config_install_context({id(98),1,{{a.slot,a.release_sha256,0,{},{}},{b.slot,b.release_sha256,0,{},{}}}});
        selection_bytes=*storage::encode_config_branch_selections({id(99),initial.registry_id,1,{a,b}});
        file_test::put(context_files.path/"install-context.json",context_bytes);
        file_test::put(selection_files.path/"selection.json",selection_bytes);
        for(auto name:NativeAbandonmentSources::names){file_test::put(observations.path/name,"closed");}
        auto r=registry();ASSERT_EQ(r->initialize(initial).outcome,Outcome::saved);
    }
    void reopen(){
        manager.reset();root.reset();publisher.reset();root_records.reset();index.reset();inputs.reset();
        index=std::make_shared<storage::BranchAbandonmentIndex>(
            std::make_unique<file_test::FaultFiles>(file_test::files(sidecar.path),sidecar_faults));
        const auto files=[](const file_test::TempRoot& dir,const std::shared_ptr<file_test::FaultControl>& faults){
            faults->forward_record_operations=true;
            return std::make_unique<file_test::FaultFiles>(file_test::files(dir.path),faults);
        };
        publisher=std::make_unique<update::RootConfigPublisher>(files(context_files,context_faults),
            files(selection_files,selection_faults),files(ledgers,ledger_faults),64U*1024U,index);
        root_records=std::make_unique<update::RootJobRecordStore>(files(records,record_faults),4,64U*1024U,index);
        inputs=std::make_unique<NativeAbandonmentSources>(file_test::files(observations.path));
        root=std::make_unique<update::RootBranchAbandonment>(*publisher,*root_records,index,*inputs);
        manager=std::make_unique<ConfigBranchPrepare>(registry(),make_config_branch_directory_factory(
            std::make_unique<file_test::FaultFiles>(file_test::files(branches.path),branch_faults)),initial,storage::StoreLimits{});
    }
    storage::ConfigBranchForkPlan plan(unsigned n){
        const auto& view=*source->current();
        const auto inventory=source->inspect_storage(view.version);
        const auto u=1000U+n*20U;
        return {id(u),id(u+1),"manager.config","single-root-to-branches-v1",std::string(64,'b'),initial.source_branch_id,
            view.version,inventory.inventory.value().inventory_sha256,2,{},id(u+2),id(u+3),id(u+4),
            {{"local",1,view.version.generation_id,id(u+5),view.hardware_profile_digest,view.content_digest}}};
    }
    void reserve_manager_jobs(unsigned first=1){
        auto r=registry();ASSERT_EQ(r->open().outcome,Outcome::loaded);
        for(unsigned i=first;i<=4;++i){ASSERT_EQ(r->begin(plan(i),change).outcome,Outcome::saved);}
        EXPECT_EQ(r->begin(plan(5),change).outcome,Outcome::capacity);
        EXPECT_EQ(r->hold_source(r->view()->revision,plan(5),change).outcome,Outcome::capacity);
    }
    storage::ConfigBranchRegistryResult cancel(const storage::ConfigBranchForkPlan& p,const update::BranchPreEffectRequest* pre_effect=nullptr){
        file_test::put(observations.path/"cancelled",p.job_id+p.operation_id);
        const auto state=manager->inspect(operation());
        if(!state.state){return state;}
        const auto apply=[&](const auto& permit){return manager->retire_abandoned(permit);};
        return pre_effect?root->run_pre_effect(*state.state,p,*pre_effect,operation(),apply):root->run(*state.state,p,operation(),apply);
    }
    void crash(const storage::ConfigBranchForkPlan& p,const std::shared_ptr<file_test::FaultControl>& faults,
        std::string_view method,std::string_view path,const update::BranchPreEffectRequest* pre_effect=nullptr){
        manager.reset();root.reset();publisher.reset();root_records.reset();inputs.reset();index.reset();
        const auto pid=::fork();ASSERT_GE(pid,0);
        if(pid==0){
            reopen();
            faults->observe=[=](auto step,auto file,bool after){
                if(after&&step==method&&file.ends_with(path)){::_exit(81);}
            };
            const auto result=cancel(p,pre_effect);
            ::dprintf(STDERR_FILENO,"Expected crash cut not reached, outcome=%u file_error=%u\n",
                static_cast<unsigned>(result.outcome),static_cast<unsigned>(result.file_error));
            ::_exit(82);
        }
        int result{};ASSERT_EQ(::waitpid(pid,&result,0),pid);
        ASSERT_TRUE(WIFEXITED(result));ASSERT_EQ(WEXITSTATUS(result),81);
        reopen();
    }
    void preserved(){
        EXPECT_EQ(file_test::get(context_files.path/"install-context.json"),context_bytes);
        EXPECT_EQ(file_test::get(selection_files.path/"selection.json"),selection_bytes);
    }
    update::RootConfigPublicationRequest metadata_request(const storage::ConfigBranchForkPlan& p){
        const auto branch=storage::branch_abandonment_identity(initial.registry_id,p);
        return {"slot-a",1,1,{"slot-b",p.target_release_sha256,1,id(510),p.job_id,p.target_branch_id,initial.reset_epoch,1,
            *storage::config_branch_target_version(p,"local"),storage::ConfigBranchPreparedReference{p.operation_id,branch->plan_sha256}}};
    }
    update::BranchPreEffectRequest setup_pre_effect(const storage::ConfigBranchForkPlan& p,
        std::vector<update::RootJobRecordSpec> specs={{"journal-binding",128},{"dispatch-intent",128}}){
        update::BranchPreEffectRequest close{id(512),{{id(511),p.job_id,id(510),"A","B",p.target_release_sha256,
            initial.reset_epoch,1,1},std::move(specs)}};
        reopen();
        EXPECT_EQ(publisher->reserve_job(close.metadata_id,metadata_request(p),operation()).outcome,Outcome::saved);
        EXPECT_TRUE(root_records->create(close.records,operation()).ok());
        const auto current=manager->inspect(operation());
        EXPECT_EQ(manager->hold_source(*source,current.state->revision,p,change,operation()).outcome,Outcome::saved);
        EXPECT_EQ(manager->prepare(*source,p,change,operation()).outcome,Outcome::saved);
        return close;
    }
};

std::vector<update::RootJobRecordSpec> horus_effect_specs() {
    return {{std::string(update::horus_emmc_install_intent), 4096}, {std::string(update::horus_emmc_install_receipt), 4096},
        {std::string(update::horus_emmc_arm_intent), 4096}, {std::string(update::horus_emmc_arm_receipt), 4096},
        {std::string(update::horus_emmc_confirm_intent), 4096}, {std::string(update::horus_emmc_confirm_receipt), 4096},
        {std::string(update::horus_emmc_last_good), 4096}};
}

TEST_F(BranchAbandonment, HorusDispatchIntentPreventsCancellationAndKeepsReservationAfterReopen) {
    const auto p=plan(1);
    const auto close=setup_pre_effect(p,horus_effect_specs());
    auto writer=root_records->open(close.records,operation());
    ASSERT_TRUE(writer.ok());
    ASSERT_TRUE(writer.session->put(update::horus_emmc_install_intent,"horus-dispatched-fixture",operation()).ok());
    writer.session.reset();
    reopen();
    EXPECT_EQ(cancel(p,&close).outcome,Outcome::maintenance);
    EXPECT_TRUE(root_records->open(close.records,operation()).ok());
    EXPECT_FALSE(index->read(p.operation_id,operation()).record);
    preserved();
}

TEST_F(BranchAbandonment, HorusUnstartedCancellationFencesMetadataRecordAndPrepareReplayAfterReopen) {
    const auto p=plan(1);
    const auto close=setup_pre_effect(p,horus_effect_specs());
    reopen();
    ASSERT_EQ(cancel(p,&close).outcome,Outcome::saved);
    reopen();
    EXPECT_EQ(cancel(p,&close).outcome,Outcome::loaded);
    EXPECT_FALSE(root_records->create(close.records,operation()).ok());
    EXPECT_EQ(publisher->reserve_job(close.metadata_id,metadata_request(p),operation()).outcome,Outcome::conflict);
    EXPECT_EQ(manager->prepare(*source,p,change,operation()).outcome,Outcome::conflict);
    preserved();
}

TEST_F(BranchAbandonment, FifthJobReservesAndPreparesAfterUnstartedJobIsReclaimed) {
    reserve_manager_jobs();reopen();
    const auto abandoned=plan(1);
    ASSERT_EQ(cancel(abandoned).outcome,Outcome::saved);
    ASSERT_EQ(cancel(abandoned).outcome,Outcome::loaded);
    reopen();
    const auto fifth=plan(5);
    const auto prepared=manager->prepare(*source,fifth,change,operation());
    ASSERT_EQ(prepared.outcome,Outcome::saved);
    ASSERT_TRUE(prepared.actual_target_verified);
    const auto selected=publisher->inspect(operation()).selection;
    ASSERT_TRUE(selected);
    const auto slot=[&](const auto& p){
        return storage::ConfigBranchSlotSelection{"slot-b",p.target_release_sha256,1,id(91),p.job_id,p.target_branch_id,
            initial.reset_epoch,1,*storage::config_branch_target_version(p,"local"),
            storage::ConfigBranchPreparedReference{p.operation_id,std::string(64,'b')}};
    };
    EXPECT_EQ(publisher->reserve_job(id(201),{"slot-a",1,1,slot(abandoned)},operation()).outcome,Outcome::conflict);
    update::RootJobRecordRequest old{{id(202),abandoned.job_id,abandoned.operation_id,"A","B",abandoned.target_release_sha256,
        initial.reset_epoch,1,1},{{"install-intent",128}}};
    EXPECT_FALSE(root_records->create(old,operation()).ok());
    EXPECT_EQ(manager->prepare(*source,abandoned,change,operation()).outcome,Outcome::conflict);
    EXPECT_EQ(manager->recover(*source,abandoned,change,operation()).outcome,Outcome::not_initialized);
    EXPECT_EQ(publisher->reserve_job(id(203),{"slot-a",1,1,slot(fifth)},operation()).outcome,Outcome::saved);
    const update::RootJobRecordRequest next{{id(204),fifth.job_id,fifth.operation_id,"A","B",fifth.target_release_sha256,
        initial.reset_epoch,1,1},{{"install-intent",128}}};
    EXPECT_TRUE(root_records->create(next,operation()).ok());
    EXPECT_EQ(manager->inspect(operation()).state->jobs.size(),4U);
    preserved();
}
TEST_F(BranchAbandonment, ReferencesOldReadersAndOpenRootReservationStopBeforeMutation) {
    reserve_manager_jobs();reopen();
    const auto p=plan(1);const auto preimage=file_test::get(registry_files.path/"registry.json");
    for(auto name:NativeAbandonmentSources::names){
        file_test::put(observations.path/name,p.job_id);
        EXPECT_EQ(cancel(p).outcome,Outcome::maintenance)<<name;
        EXPECT_EQ(file_test::get(registry_files.path/"registry.json"),preimage);
        EXPECT_FALSE(std::filesystem::exists(sidecar.path/"index.json"));
        file_test::put(observations.path/name,"closed");
    }
    update::RootJobRecordRequest referenced{{id(202),p.job_id,id(91),"A","B",p.target_release_sha256,initial.reset_epoch,1,1},
        {{"install-intent",128}}};
    auto reservation=root_records->create(referenced,operation());
    ASSERT_TRUE(reservation.ok());
    EXPECT_EQ(cancel(p).outcome,Outcome::maintenance);
    reservation.session.reset();
    EXPECT_EQ(cancel(p).outcome,Outcome::maintenance);
    EXPECT_EQ(manager->prepare(*source,plan(5),change,operation()).outcome,Outcome::capacity);
    EXPECT_EQ(file_test::get(registry_files.path/"registry.json"),preimage);
    preserved();
}
TEST_F(BranchAbandonment, FactoryFallbackSelectionStillProtectsTheTargetBranch) {
    reserve_manager_jobs();
    const auto p=plan(1);
    auto selection=storage::parse_config_branch_selections(selection_bytes).document->selections();
    selection.slots[1].branch_id=p.target_branch_id;
    selection_bytes=*storage::encode_config_branch_selections(selection);
    file_test::put(selection_files.path/"selection.json",selection_bytes);
    reopen();
    const auto preimage=file_test::get(registry_files.path/"registry.json");
    EXPECT_EQ(cancel(p).outcome,Outcome::conflict);
    EXPECT_EQ(file_test::get(registry_files.path/"registry.json"),preimage);
    EXPECT_FALSE(std::filesystem::exists(sidecar.path/"index.json"));
    preserved();
}
TEST_F(BranchAbandonment, PreEffectInspectionRequiresBothExactFinalizedUnusedReservations) {
    reopen();
    const auto p=plan(1);
    const auto proof=storage::branch_abandonment_identity(initial.registry_id,p);
    ASSERT_TRUE(proof);
    const update::RootConfigPublicationRequest metadata{"slot-a",1,1,
        {"slot-b",p.target_release_sha256,1,id(410),p.job_id,p.target_branch_id,initial.reset_epoch,1,
            *storage::config_branch_target_version(p,"local"),storage::ConfigBranchPreparedReference{p.operation_id,proof->plan_sha256}}};
    const update::RootJobRecordRequest records{{id(411),p.job_id,id(410),"A","B",p.target_release_sha256,initial.reset_epoch,1,1},
        {{"journal-binding",128}}};
    const auto inspect=[&](const auto& plan,const auto& request,storage::FileOperation op){
        return update::inspect_branch_pre_effect_resources(*publisher,*root_records,plan,id(412),request,op);
    };
    ASSERT_EQ(publisher->reserve_job(id(412),metadata,operation()).outcome,Outcome::saved);
    EXPECT_FALSE(inspect(p,records,operation())); // An in-process grant is still live.
    reopen();
    EXPECT_FALSE(inspect(p,records,operation())); // The record reservation is missing.
    auto live_records=root_records->create(records,operation());
    ASSERT_TRUE(live_records.ok());
    EXPECT_FALSE(inspect(p,records,operation())); // The record writer is still live.
    live_records.session.reset();
    reopen();
    const auto first=inspect(p,records,operation());
    ASSERT_TRUE(first);
    EXPECT_EQ(first,inspect(p,records,operation()));
    EXPECT_FALSE(inspect(p,records,{}));
    auto wrong=records;wrong.scope.generation=2;
    EXPECT_FALSE(inspect(p,wrong,operation()));
    EXPECT_FALSE(inspect(plan(2),records,operation()));
    std::stop_source stop;stop.request_stop();
    EXPECT_FALSE(inspect(p,records,{operation().deadline,stop.get_token()}));
    auto opened=root_records->open(records,operation());ASSERT_TRUE(opened.ok());
    ASSERT_TRUE(opened.session->put("journal-binding","used",operation()).ok());
    opened.session.reset();reopen();
    EXPECT_FALSE(inspect(p,records,operation()));
    EXPECT_FALSE(std::filesystem::exists(sidecar.path/"index.json"));
    preserved();
}
TEST_F(BranchAbandonment, PreEffectCloseSurvivesAllOwnerCutsAndReleasesOnlyMatchingHold) {
    auto registry_setup=registry();ASSERT_EQ(registry_setup->open().outcome,Outcome::loaded);
    for(unsigned n=1;n<4;++n){ASSERT_EQ(registry_setup->begin(plan(n),change).outcome,Outcome::saved);}
    registry_setup.reset();
    const auto p=plan(4);
    const auto close=setup_pre_effect(p);
    const auto stage_a=context_files.path/("install-"+close.metadata_id+".tmp");
    const auto stage_b=selection_files.path/("selection-"+close.metadata_id+".tmp");
    ASSERT_TRUE(std::filesystem::exists(stage_a));ASSERT_TRUE(std::filesystem::exists(stage_b));
    EXPECT_EQ(cancel(p,&close).outcome,Outcome::maintenance); // Outstanding Root metadata handle.
    reopen();
    EXPECT_EQ(cancel(p).outcome,Outcome::conflict); // Ordinary abandonment cannot clear a live hold.
    file_test::put(observations.path/"archive",p.job_id);
    EXPECT_EQ(cancel(p,&close).outcome,Outcome::maintenance);
    EXPECT_FALSE(std::filesystem::exists(sidecar.path/"index.json")&&index->read(p.operation_id,operation()).record);
    file_test::put(observations.path/"archive","closed");
    ASSERT_TRUE(update::inspect_branch_pre_effect_resources(*publisher,*root_records,p,close.metadata_id,close.records,operation()));
    ASSERT_TRUE(storage::config_branch_can_abandon(*manager->inspect(operation()).state,p,
        *publisher->inspect(operation()).selection,true));
    ASSERT_NO_FATAL_FAILURE(crash(p,sidecar_faults,"replace","index.json",&close));
    EXPECT_EQ(index->admit(id(510),id(521),id(522),operation()),Outcome::conflict);
    EXPECT_EQ(manager->release_source(*source,p,id(523),change,operation()).outcome,Outcome::conflict);
    EXPECT_EQ(manager->inspect(operation()).state->jobs.size(),4U);
    ASSERT_NO_FATAL_FAILURE(crash(p,ledger_faults,"publish",".retiring",&close));
    ASSERT_NO_FATAL_FAILURE(crash(p,context_faults,"unlink",".tmp",&close));
    EXPECT_FALSE(std::filesystem::exists(stage_a));EXPECT_TRUE(std::filesystem::exists(stage_b));
    ASSERT_NO_FATAL_FAILURE(crash(p,selection_faults,"unlink",".tmp",&close));
    ASSERT_NO_FATAL_FAILURE(crash(p,ledger_faults,"unlink","manifest.json",&close));
    ASSERT_NO_FATAL_FAILURE(crash(p,record_faults,"publish",".retiring",&close));
    EXPECT_TRUE(manager->inspect(operation()).state->maintenance);
    ASSERT_NO_FATAL_FAILURE(crash(p,registry_faults,"replace","registry.json",&close));
    EXPECT_FALSE(manager->inspect(operation()).state->maintenance);
    ASSERT_EQ(cancel(p,&close).outcome,Outcome::loaded);
    EXPECT_TRUE(index->read(p.operation_id,operation()).completed);
    EXPECT_TRUE(publisher->inspect_jobs(operation()).jobs.empty());
    EXPECT_TRUE(root_records->inspect_inventory(operation()).jobs.empty());
    EXPECT_FALSE(std::filesystem::exists(stage_b));
    EXPECT_EQ(publisher->reserve_job(close.metadata_id,metadata_request(p),operation()).outcome,Outcome::conflict);
    EXPECT_FALSE(root_records->create(close.records,operation()).ok());
    EXPECT_EQ(manager->prepare(*source,plan(5),change,operation()).outcome,Outcome::saved);
    preserved();
}
TEST_F(BranchAbandonment, PreEffectCloseRefusesSealedMetadataBeforePublication) {
    const auto p=plan(1);
    const auto close=setup_pre_effect(p);
    context_faults->fault=[](auto method,auto path,bool after)->std::optional<FileError>{
        if(!after&&method=="replace"&&path=="install-context.json"){return FileError::io;}
        return {};
    };
    EXPECT_NE(publisher->publish(metadata_request(p),operation()).outcome,Outcome::saved);
    context_faults->fault={};
    reopen();
    const auto ledger=publisher->inspect_jobs(operation());
    ASSERT_EQ(ledger.jobs.size(),1U);
    ASSERT_EQ(ledger.jobs[0].observed_phase,update::RootConfigJobPhase::reserved);
    EXPECT_FALSE(publisher->inspect_unused_metadata(ledger.jobs[0],operation()));
    EXPECT_EQ(cancel(p,&close).outcome,Outcome::maintenance);
    EXPECT_FALSE(index->read(p.operation_id,operation()).record);
    EXPECT_TRUE(manager->inspect(operation()).state->maintenance);
    preserved();
}
TEST_F(BranchAbandonment, DetachedMetadataWillNotRemoveAReplacementExtent) {
    const auto p=plan(1);
    const auto close=setup_pre_effect(p);
    const auto stage=context_files.path/("install-"+close.metadata_id+".tmp");
    ASSERT_NO_FATAL_FAILURE(crash(p,ledger_faults,"publish",".retiring",&close));
    std::filesystem::rename(stage,foreign.path/"original");
    file_test::put(stage,"foreign reservation");
    EXPECT_EQ(cancel(p,&close).outcome,Outcome::recovery_required);
    EXPECT_EQ(file_test::get(stage),"foreign reservation");
    EXPECT_TRUE(manager->inspect(operation()).state->maintenance);
    EXPECT_FALSE(index->read(p.operation_id,operation()).completed);
    std::filesystem::rename(stage,foreign.path/"replacement");
    std::filesystem::rename(foreign.path/"original",stage);
    EXPECT_EQ(cancel(p,&close).outcome,Outcome::saved);
    EXPECT_EQ(file_test::get(foreign.path/"replacement"),"foreign reservation");
    preserved();
}
TEST_F(BranchAbandonment, CompletedResetMakesAnUnreferencedOldJobReclaimable) {
    reserve_manager_jobs();
    const auto old=plan(1);
    auto r=registry();ASSERT_EQ(r->open().outcome,Outcome::loaded);
    const storage::ConfigBranchBarrier fence{initial.source_branch_id,id(400),initial.source,change};
    ASSERT_EQ(r->fence_reset(fence).outcome,Outcome::saved);
    r.reset();reopen();
    EXPECT_EQ(cancel(old).outcome,Outcome::conflict);
    EXPECT_FALSE(std::filesystem::exists(sidecar.path/"index.json"));
    manager.reset();r=registry();ASSERT_EQ(r->open().outcome,Outcome::loaded);
    const storage::ConfigResetPlan reset{initial.source,fence.operation_id,change,id(401),{std::string(64,'a'),
        {{"site.json","lab.site","1","{\"value\":2}"}}},std::string(64,'c'),{"local"},{"config_store"}};
    ASSERT_EQ(source->prepare_reset(reset).outcome,storage::ResetOutcome::pending);
    for(unsigned i=0;i<24&&source->reset_state()->pending;++i){
        const auto result=source->advance_reset(reset.operation_id);
        ASSERT_TRUE(result.outcome==storage::ResetOutcome::pending||result.outcome==storage::ResetOutcome::completed);
    }
    const auto settled=source->verified_reset_state();ASSERT_TRUE(settled&&settled->completed);
    ASSERT_EQ(r->complete_reset(*settled->completed).outcome,Outcome::saved);
    ASSERT_FALSE(storage::config_branch_job_eligible(*r->view(),r->view()->jobs[0]));
    auto selections=storage::parse_config_branch_selections(selection_bytes).document->selections();
    ++selections.revision;
    selections.slots[0].initial_version=r->view()->source;
    selections.slots[0].reset_epoch=r->view()->reset_epoch;
    selections.slots[0].reset_generation=r->view()->reset_generation;
    r.reset();publisher.reset();
    selection_bytes=*storage::encode_config_branch_selections(selections);
    file_test::put(selection_files.path/"selection.json",selection_bytes);
    reopen();
    ASSERT_EQ(cancel(old).outcome,Outcome::saved);
    EXPECT_EQ(manager->inspect(operation()).state->jobs.size(),3U);
    EXPECT_EQ(index->admit(old.operation_id,old.job_id,old.target_branch_id,operation()),Outcome::conflict);
    preserved();
}
TEST_F(BranchAbandonment, PreparedTargetAndRecordedInodeSurviveDetachCrash) {
    reopen();
    const auto p=plan(1);
    ASSERT_EQ(manager->prepare(*source,p,change,operation()).outcome,Outcome::saved);
    const auto target=branches.path/p.target_branch_id;
    ASSERT_TRUE(std::filesystem::exists(target/"store.json"));
    manager.reset();reserve_manager_jobs(2);
    reopen();
    ASSERT_NO_FATAL_FAILURE(crash(p,branch_faults,"publish",".retiring"));
    EXPECT_EQ(manager->prepare(*source,plan(5),change,operation()).outcome,Outcome::maintenance);
    ASSERT_TRUE(std::filesystem::exists(branches.path/(p.target_branch_id+".retiring")));
    ASSERT_NO_FATAL_FAILURE(crash(p,branch_faults,"unlink",".retiring/owner.lock"));
    ASSERT_NO_FATAL_FAILURE(crash(p,branch_faults,"sync",".retiring"));
    ASSERT_EQ(cancel(p).outcome,Outcome::saved);
    EXPECT_FALSE(std::filesystem::exists(target));
    EXPECT_EQ(manager->prepare(*source,p,change,operation()).outcome,Outcome::conflict);
    preserved();
}
TEST_F(BranchAbandonment, PartialCopyReopensAfterRootIntentAndFinalRegistryReplace) {
    reopen();
    const auto p=plan(1);
    branch_faults->fault=[](auto method,auto path,bool after)->std::optional<FileError>{
        if(!after&&method=="mkdir"&&path=="bindings"){return FileError::io;}
        return {};
    };
    EXPECT_NE(manager->prepare(*source,p,change,operation()).outcome,Outcome::saved);
    branch_faults->fault={};
    ASSERT_TRUE(std::filesystem::exists(branches.path/p.target_branch_id/"owner.lock"));
    manager.reset();reserve_manager_jobs(2);reopen();
    ASSERT_NO_FATAL_FAILURE(crash(p,sidecar_faults,"write",".tmp"));
    EXPECT_EQ(manager->prepare(*source,plan(5),change,operation()).outcome,Outcome::maintenance);
    ASSERT_NO_FATAL_FAILURE(crash(p,sidecar_faults,"replace","index.json"));
    EXPECT_EQ(manager->prepare(*source,p,change,operation()).outcome,Outcome::conflict);
    ASSERT_NO_FATAL_FAILURE(crash(p,registry_faults,"replace","registry.json"));
    EXPECT_FALSE(std::filesystem::exists(branches.path/p.target_branch_id));
    ASSERT_EQ(manager->inspect(operation()).state->jobs.size(),3U);
    EXPECT_EQ(manager->prepare(*source,plan(5),change,operation()).outcome,Outcome::maintenance);
    ASSERT_EQ(cancel(p).outcome,Outcome::loaded);
    EXPECT_EQ(manager->prepare(*source,plan(5),change,operation()).outcome,Outcome::saved);
    EXPECT_EQ(manager->prepare(*source,p,change,operation()).outcome,Outcome::conflict);
    preserved();
}
TEST_F(BranchAbandonment, ExactStagedTargetPinCanBeSettledAfterPrepareCrash) {
    const auto p=plan(1);
    const auto pid=::fork();ASSERT_GE(pid,0);
    if(pid==0){
        reopen();
        sidecar_faults->observe=[](auto step,auto path,bool after){
            if(after&&step=="write"&&path.ends_with(".tmp")){::_exit(81);}
        };
        (void)manager->prepare(*source,p,change,operation());::_exit(82);
    }
    int result{};ASSERT_EQ(::waitpid(pid,&result,0),pid);
    ASSERT_TRUE(WIFEXITED(result));ASSERT_EQ(WEXITSTATUS(result),81);
    reopen();
    EXPECT_EQ(manager->prepare(*source,plan(2),change,operation()).outcome,Outcome::maintenance);
    const auto actual=branches.path/p.target_branch_id;
    const file_test::TempRoot sidelined;
    const auto moved=sidelined.path/"original";
    std::filesystem::rename(actual,moved);
    {auto other=file_test::files(foreign.path);ASSERT_TRUE(other->write_new("sentinel","keep").ok());}
    std::filesystem::rename(foreign.path,actual);
    EXPECT_NE(manager->recover(*source,p,change,operation()).outcome,Outcome::saved);
    EXPECT_EQ(file_test::get(actual/"sentinel"),"keep");
    EXPECT_FALSE(std::filesystem::exists(sidecar.path/"index.json"));
    std::filesystem::rename(actual,foreign.path);
    std::filesystem::rename(moved,actual);
    // Only the pin survives this crash. The incomplete copy must be cancelled,
    // never imported as a successful prepared target.
    EXPECT_NE(manager->recover(*source,p,change,operation()).outcome,Outcome::saved);
    ASSERT_TRUE(std::filesystem::exists(sidecar.path/"index.json"));
    ASSERT_EQ(cancel(p).outcome,Outcome::saved);
    EXPECT_FALSE(std::filesystem::exists(actual));
    EXPECT_EQ(manager->prepare(*source,p,change,operation()).outcome,Outcome::conflict);
    preserved();
}
TEST_F(BranchAbandonment, LostLeaseBeforeUnlinkRetainsPendingAndChargesQuota) {
    reopen();
    const auto p=plan(1);
    ASSERT_EQ(manager->prepare(*source,p,change,operation()).outcome,Outcome::saved);
    manager.reset();reserve_manager_jobs(2);reopen();
    branch_faults->observe=[&](auto method,auto path,bool after){
        if(after&&method=="publish"&&path.ends_with(".retiring")){inputs->allow=false;}
    };
    EXPECT_EQ(cancel(p).outcome,Outcome::cancelled);
    EXPECT_EQ(manager->inspect(operation()).state->jobs.size(),4U);
    const auto detached=branches.path/(p.target_branch_id+".retiring");
    EXPECT_TRUE(std::filesystem::exists(detached/"store.json"));
    branch_faults->observe={};
    reopen();
    ASSERT_EQ(cancel(p).outcome,Outcome::saved);
    EXPECT_FALSE(std::filesystem::exists(detached));
    preserved();
}
TEST_F(BranchAbandonment, UnrecordedReplacementCannotBeRemoved) {
    reserve_manager_jobs();reopen();
    const auto p=plan(1);
    {
        auto raw=file_test::files(foreign.path);
        ASSERT_TRUE(raw->write_new("sentinel","keep").ok());
    }
    const auto target=branches.path/p.target_branch_id;
    std::filesystem::rename(foreign.path,target);
    EXPECT_EQ(cancel(p).outcome,Outcome::recovery_required);
    EXPECT_EQ(file_test::get(target/"sentinel"),"keep");
    ASSERT_EQ(manager->inspect(operation()).state->jobs.size(),4U);
    preserved();
}

enum class RolloverCut { staged_registry, registry_sync_lost, detached_branch };
class BranchRollover : public ::testing::TestWithParam<RolloverCut> {};

TEST_P(BranchRollover, FifthJobPreparesAfterInterruptedRollover) {
    using storage::StoreOutcome;
    using file_test::identifier;
    file_test::TempRoot root,registry_root,legacy;
    const auto faults=std::make_shared<file_test::FaultControl>();
    const auto registry_faults=std::make_shared<file_test::FaultControl>();
    const auto factory=[&] {
        return make_config_branch_directory_factory(std::make_unique<file_test::FaultFiles>(
            file_test::files(root.path),faults),4);
    };
    auto dirs=factory();
    auto registry=std::make_unique<storage::ConfigBranchRegistry>(file_test::files(registry_root.path));
    storage::StoreLimits limits;
    auto source=std::make_unique<storage::FileConfigStore>(file_test::files(legacy.path),limits);
    const std::string profile(64,'a'),release(64,'b');
    const storage::ChangeContext context{identifier(501),storage::ChangeSource::service,identifier(502)};
    const auto candidate=[&](unsigned generation){
        return storage::FileConfigCandidate{profile,{{"site.json","lab.site","1",
            "{\"value\":"+std::to_string(generation)+"}"}}};
    };
    const auto initial=candidate(0);
    ASSERT_EQ(source->initialize_audited("local",identifier(1),identifier(2),initial,identifier(3),context).outcome,
        StoreOutcome::saved);
    const storage::ConfigBranchRegistryState initial_registry{identifier(100),identifier(101),identifier(40),
        source->current()->version,1,{},{}};
    ASSERT_EQ(registry->initialize(initial_registry).outcome,StoreOutcome::saved);
    auto branch_id=initial_registry.source_branch_id;
    const auto make_plan=[&](unsigned generation){
        const auto view=source->current();
        const auto inventory=source->inspect_storage(view->version);
        const auto id=1000U+generation*20U;
        return storage::ConfigBranchForkPlan{identifier(id),identifier(id+1),"manager.config","single-root-to-branches-v1",release,
            branch_id,view->version,inventory.inventory.value().inventory_sha256,inventory.inventory->control.format_version,{},
            identifier(id+2),identifier(id+3),identifier(id+4),{{"local",view->version.revision,view->version.generation_id,
                identifier(id+5),view->hardware_profile_digest,view->content_digest}}};
    };
    std::vector<storage::ConfigBranchForkPlan> prepared;
    std::vector<std::shared_ptr<const storage::FileConfigSnapshot>> saved;
    for (unsigned generation=1;generation<=4;++generation) {
        const auto plan=make_plan(generation);
        ASSERT_EQ(registry->hold_source(registry->view()->revision,plan,context).outcome,StoreOutcome::saved);
        ASSERT_EQ(registry->begin(plan,context).outcome,StoreOutcome::saved);
        auto opened=dirs->open(plan.target_branch_id,BranchFilesMode::create);
        ASSERT_TRUE(opened.files);
        const auto imported=[&]{
            storage::FileConfigStore target(std::move(opened.files),limits);
            return source->prepare_branch(target,plan,context);
        }();
        ASSERT_EQ(imported.outcome,StoreOutcome::saved);
        ASSERT_EQ(registry->prepared(plan.operation_id,imported,limits).outcome,StoreOutcome::saved);
        ASSERT_EQ(registry->release_source(plan,identifier(600+generation),context).outcome,StoreOutcome::saved);
        opened=dirs->open(plan.target_branch_id,BranchFilesMode::existing);
        ASSERT_TRUE(opened.files);
        source=std::make_unique<storage::FileConfigStore>(std::move(opened.files),limits);
        ASSERT_EQ(source->open("local").outcome,StoreOutcome::loaded);
        // Each branch receives a real save before becoming the next source.
        // Identical payloads cannot detect loss of a current/fallback edit.
        const auto changed=source->commit_audited(candidate(generation),source->current()->version,
            identifier(9000+generation),context);
        ASSERT_EQ(changed.outcome,StoreOutcome::saved);
        saved.push_back(source->current());
        branch_id=plan.target_branch_id;
        prepared.push_back(plan);
    }
    const auto fifth=make_plan(5);
    const auto baseline=registry->view();
    const auto original=file_test::get(registry_root.path/"registry.json");
    EXPECT_EQ(registry->hold_source(baseline->revision,fifth,context).outcome,StoreOutcome::capacity);
    EXPECT_EQ(file_test::get(registry_root.path/"registry.json"),original);
    EXPECT_TRUE(registry->view()->maintenance->release);
    EXPECT_EQ(dirs->open(fifth.target_branch_id,BranchFilesMode::create).error,FileError::limit);

    storage::ConfigBranchSelections selected{identifier(9),initial_registry.registry_id,4,{}};
    for (std::size_t i=2;i<prepared.size();++i) {
        const auto& plan=prepared[i];
        const auto found=std::ranges::find_if(baseline->jobs,[&](const auto& row){return row.plan.operation_id==plan.operation_id;});
        ASSERT_NE(found,baseline->jobs.end());
        ASSERT_TRUE(found->prepared);
        const auto kept=storage::config_branch_target_version(plan,"local");
        ASSERT_TRUE(kept);
        selected.slots.push_back({i==2?"slot-a":"slot-b",release,i+1,plan.job_id,plan.job_id,plan.target_branch_id,
            baseline->reset_epoch,baseline->reset_generation,*kept,
            storage::ConfigBranchPreparedReference{plan.operation_id,found->prepared->plan_sha256}});
    }
    const auto encoded=storage::encode_config_branch_selections(selected);
    ASSERT_TRUE(encoded);
    const auto selection=storage::parse_config_branch_selections(*encoded).document;
    ASSERT_TRUE(selection);
    ASSERT_NE(saved[2]->content_digest,saved[3]->content_digest);
    const auto active=storage::ConfigBranchRegistryState{baseline->registry_id,baseline->reset_epoch,branch_id,
        source->current()->version,1,{}, {},baseline->reset_generation};
    const std::array retirements{prepared[0].job_id,prepared[1].job_id};
    const std::string checkpoint(64,'c');
    source.reset();
    registry.reset();
    dirs.reset();
    const auto worker=::fork();
    ASSERT_GE(worker,0);
    if (worker==0) {
        if (GetParam()==RolloverCut::detached_branch) {
            faults->observe=[](auto method,auto leaf,bool after){
                if (method=="publish"&&after&&leaf.ends_with(".retiring")) { ::_exit(83); }
            };
        } else if (GetParam()==RolloverCut::staged_registry) {
            registry_faults->observe=[](auto method,auto leaf,bool after){
                if (method=="write"&&after&&leaf.starts_with("rollover.")) { ::_exit(83); }
            };
        } else {
            registry_faults->observe=[](auto method,auto leaf,bool after){
                if (method=="replace"&&after&&leaf=="registry.json") { ::_exit(83); }
            };
        }
        ConfigBranchPrepare owner(std::make_unique<storage::ConfigBranchRegistry>(std::make_unique<file_test::FaultFiles>(
            file_test::files(registry_root.path),registry_faults)),
            factory(),active,limits);
        const auto outcome=owner.roll_over(baseline->revision,*selection,checkpoint,retirements,{});
        ::_exit(outcome.outcome==StoreOutcome::saved?84:85);
    }
    int status{};
    ASSERT_EQ(::waitpid(worker,&status,0),worker);
    ASSERT_TRUE(WIFEXITED(status));
    ASSERT_EQ(WEXITSTATUS(status),83);
    const auto startup=[&](const storage::ConfigBranchSlotSelection& slot){
        return open_config_branch_startup({std::make_unique<storage::ConfigBranchRegistry>(file_test::files(registry_root.path)),
            factory(),initial_registry.source_branch_id,{},profile,limits,limits},selection,
            std::make_shared<RolloverBoot>(ConfigBranchBootIdentity{identifier(10),slot.slot,slot.release_sha256,
                slot.install_generation,slot.install_operation_id,slot.job_id,selection->sha256()}));
    };
    const auto check_selected=[&]{
        for (std::size_t i=0;i<selected.slots.size();++i) {
            const auto& slot=selected.slots[i];
            const auto& expected=*saved[i+2];
            const auto boot=startup(slot);
            ASSERT_EQ(boot.outcome,StoreOutcome::loaded);
            ASSERT_TRUE(boot.store&&boot.store->current());
            EXPECT_EQ(boot.version,expected.version);
            EXPECT_NE(boot.version,slot.initial_version);
            EXPECT_EQ(boot.store->current()->hardware_profile_digest,expected.hardware_profile_digest);
            EXPECT_EQ(boot.store->current()->content_digest,expected.content_digest);
            EXPECT_EQ(boot.store->current()->files,expected.files);
        }
    };
    ASSERT_NO_FATAL_FAILURE(check_selected());
    auto running=startup(selected.slots.back());
    ASSERT_EQ(running.outcome,StoreOutcome::loaded);
    const auto pending=running.branches->inspect({});
    ASSERT_TRUE(pending.state);
    if (GetParam()!=RolloverCut::staged_registry) {
        ASSERT_TRUE(pending.state->rollover);
        EXPECT_EQ(pending.state->format_version,3U);
        EXPECT_EQ(pending.state->rollover->pending.size(),2U);
        EXPECT_EQ(running.branches->hold_source(*running.store,pending.state->revision,fifth,context,{}).outcome,
            StoreOutcome::maintenance);
        EXPECT_EQ(running.branches->fence_reset({branch_id,identifier(770),fifth.expected_source,context},{}).outcome,
            StoreOutcome::maintenance);
    } else {
        EXPECT_FALSE(pending.state->rollover);
        EXPECT_EQ(file_test::get(registry_root.path/"registry.json"),original);
        EXPECT_TRUE(std::filesystem::is_directory(root.path/prepared[0].target_branch_id));
        EXPECT_EQ(running.branches->hold_source(*running.store,pending.state->revision,fifth,context,{}).outcome,
            StoreOutcome::capacity);
    }
    const auto recovered=running.branches->roll_over(baseline->revision,*selection,checkpoint,retirements,{});
    ASSERT_EQ(recovered.outcome,StoreOutcome::saved);
    ASSERT_TRUE(recovered.state&&recovered.state->rollover);
    EXPECT_TRUE(recovered.state->rollover->pending.empty());
    EXPECT_EQ(recovered.state->jobs.size(),2U);
    EXPECT_EQ(recovered.state->lineage_anchors.size(),2U);
    for (std::size_t i=0;i<2;++i) {
        EXPECT_FALSE(std::filesystem::exists(root.path/prepared[i].target_branch_id));
        EXPECT_FALSE(std::filesystem::exists(root.path/(prepared[i].target_branch_id+".retiring")));
    }
    EXPECT_EQ(running.branches->hold_source(*running.store,baseline->revision,fifth,context,{}).outcome,StoreOutcome::conflict);
    ASSERT_EQ(running.branches->hold_source(*running.store,recovered.state->revision,fifth,context,{}).outcome,StoreOutcome::saved);
    const auto result=running.branches->prepare(*running.store,fifth,context,{});
    ASSERT_EQ(result.outcome,StoreOutcome::saved);
    ASSERT_TRUE(result.actual_target_verified);
    ASSERT_TRUE(result.job&&result.job->prepared);
    EXPECT_EQ(running.branches->release_source(*running.store,fifth,identifier(605),context,{}).outcome,StoreOutcome::saved);
    running={};
    {
        auto reopened=factory();
        auto opened=reopened->open(fifth.target_branch_id,BranchFilesMode::existing);
        ASSERT_TRUE(opened.files);
        storage::FileConfigStore target(std::move(opened.files),limits);
        ASSERT_EQ(target.open("local").outcome,StoreOutcome::loaded);
        ASSERT_TRUE(target.current());
        EXPECT_EQ(target.current()->hardware_profile_digest,saved.back()->hardware_profile_digest);
        EXPECT_EQ(target.current()->files,saved.back()->files);
        ASSERT_EQ(target.commit_audited(candidate(5),target.current()->version,identifier(9005),context).outcome,
            StoreOutcome::saved);
        EXPECT_NE(target.current()->content_digest,saved.back()->content_digest);
    }
    ASSERT_NO_FATAL_FAILURE(check_selected());
}
INSTANTIATE_TEST_SUITE_P(ProcessExit,BranchRollover,
    ::testing::Values(RolloverCut::staged_registry,RolloverCut::registry_sync_lost,RolloverCut::detached_branch));
} // namespace
