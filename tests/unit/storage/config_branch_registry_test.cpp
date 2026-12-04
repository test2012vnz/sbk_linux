#include <sbk_edge/storage/config_branch_registry.hpp>
#include <sbk_edge/storage/config_reset.hpp>
#include "support/durable_test_support.hpp"
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

namespace {
using namespace file_test;
using namespace sbk::edge::storage;
using J=nlohmann::json;
TEST(BranchRegistryCodec, GoldenInitialRegistryIsCanonicalAndClosed) {
    const auto raw=get(std::filesystem::path(SBK_EDGE_SOURCE_ROOT)/"tests/fixtures/storage/config-branch-registry-v1.json");
    const auto decoded=decode_config_branch_registry(raw); ASSERT_TRUE(decoded);
    EXPECT_EQ(encode_config_branch_registry(*decoded),raw);
    EXPECT_EQ(decoded->revision,1U); EXPECT_EQ(decoded->reset_generation,1U); EXPECT_TRUE(decoded->jobs.empty());
}
class BranchRegistry : public ::testing::Test {
protected:
    TempRoot root,from,to;
    std::shared_ptr<FaultControl> faults=std::make_shared<FaultControl>();
    std::unique_ptr<ConfigBranchRegistry> registry;
    std::unique_ptr<FileConfigStore> source,target;
    ChangeContext context{identifier(501),ChangeSource::service,identifier(502)};
    StoreLimits limits;
    FileConfigCandidate candidate(unsigned value=1) { return {std::string(64,'a'),{{"site.json","lab.site","1",J{{"value",value}}.dump()}}}; }
    void SetUp() override {
        limits.retained_generations=16;
        source=std::make_unique<FileConfigStore>(files(from.path)); target=std::make_unique<FileConfigStore>(files(to.path),limits);
        ASSERT_EQ(source->initialize_audited("local",identifier(1),identifier(2),candidate(),identifier(3),context).outcome,StoreOutcome::saved);
        make(); ASSERT_EQ(registry->initialize(bootstrap()).outcome,StoreOutcome::saved);
    }
    void make() { registry=std::make_unique<ConfigBranchRegistry>(std::make_unique<FaultFiles>(files(root.path),faults)); }
    ConfigBranchRegistryState bootstrap() { return {identifier(100),identifier(101),identifier(40),source->current()->version,1,{}, {}}; }
    ConfigBranchForkPlan plan(unsigned operation=50) {
        const auto inventory=source->inspect_storage(source->current()->version);
        if (!inventory.inventory) { throw std::runtime_error("source scan failed"); }
        const auto& view=*source->current();
        return {identifier(operation),identifier(operation+1),"manager.config","single-root-to-branches-v1",std::string(64,'b'),identifier(40),
            view.version,inventory.inventory->inventory_sha256,2,{},identifier(operation+100),identifier(operation+200),identifier(operation+300),
            {{"local",view.version.revision,view.version.generation_id,identifier(operation+400),view.hardware_profile_digest,view.content_digest}}};
    }
    ConfigBranchImportResult import(const ConfigBranchForkPlan& value) {
        const auto begun=registry->begin(value,context);
        if (begun.outcome!=StoreOutcome::saved) { throw std::runtime_error("begin failed"); }
        return source->prepare_branch(*target,value,context);
    }
    void reset(unsigned operation,unsigned epoch) {
        const auto expected=source->current()->version;
        ASSERT_EQ(registry->fence_reset({identifier(40),identifier(operation),expected,context}).outcome,StoreOutcome::saved);
        const ConfigResetPlan reset{expected,identifier(operation),context,identifier(epoch),candidate(0),std::string(64,'c'),{"local"},{"config_store"}};
        ASSERT_EQ(source->prepare_reset(reset).outcome,ResetOutcome::pending);
        for (unsigned i=0;i<24 && source->reset_state()->pending;++i) {
            const auto result=source->advance_reset(reset.operation_id);
            ASSERT_TRUE(result.outcome==ResetOutcome::pending || result.outcome==ResetOutcome::completed);
        }
        ASSERT_FALSE(source->reset_state()->pending);
        const auto actual=source->verified_reset_state(); ASSERT_TRUE(actual); ASSERT_TRUE(actual->completed);
        ASSERT_EQ(registry->complete_reset(*actual->completed).outcome,StoreOutcome::saved);
    }
};
TEST_F(BranchRegistry, PersistsActualImportAndReopensWithOwnedLifetime) {
    const auto value=plan(); const auto original=source->current()->version; const auto imported=import(value);
    ASSERT_EQ(imported.outcome,StoreOutcome::saved);
    const auto saved=registry->prepared(value.operation_id,imported,limits);
    ASSERT_EQ(saved.outcome,StoreOutcome::saved); ASSERT_TRUE(saved.state); ASSERT_TRUE(saved.state->jobs[0].prepared);
    const auto held=saved.state; const auto bytes=get(root.path/"registry.json");
    const auto decoded=decode_config_branch_registry(bytes); ASSERT_TRUE(decoded);
    EXPECT_EQ(encode_config_branch_registry(*decoded),bytes);
    EXPECT_EQ(held->jobs[0].prepared->inventory_sha256,imported.destination->inventory_sha256);
    registry.reset(); make(); const auto reopened=registry->open(); ASSERT_EQ(reopened.outcome,StoreOutcome::loaded);
    EXPECT_EQ(encode_config_branch_registry(*reopened.state),bytes);
    EXPECT_EQ(source->current()->version,original); EXPECT_TRUE(config_branch_job_eligible(*held,held->jobs[0]));
}
TEST_F(BranchRegistry, ImportedResultMustMatchPlanAndFreshTargetVersions) {
    const auto value=plan(); auto imported=import(value); ASSERT_EQ(imported.outcome,StoreOutcome::saved);
    const auto before=get(root.path/"registry.json");
    auto bad=imported; bad.plan_sha256=std::string(64,'f');
    EXPECT_EQ(registry->prepared(value.operation_id,bad,limits).outcome,StoreOutcome::invalid_input);
    bad=imported; bad.destination->bindings[0].active=source->current()->version;
    EXPECT_EQ(registry->prepared(value.operation_id,bad,limits).outcome,StoreOutcome::invalid_input);
    EXPECT_EQ(get(root.path/"registry.json"),before);
    ASSERT_EQ(registry->prepared(value.operation_id,imported,limits).outcome,StoreOutcome::saved);
    auto malformed=J::parse(get(root.path/"registry.json")); malformed["jobs"][0]["prepared"]["recovered"]=1;
    EXPECT_FALSE(decode_config_branch_registry(malformed.dump()));
}
TEST_F(BranchRegistry, DuplicateOperationIsIdempotentAndBoundedJobsNeverOverwrite) {
    const auto value=plan(); ASSERT_EQ(registry->begin(value,context).outcome,StoreOutcome::saved);
    const auto before=get(root.path/"registry.json");
    EXPECT_EQ(registry->begin(value,context).outcome,StoreOutcome::loaded);
    auto wrong=context; wrong.actor_id=identifier(900);
    EXPECT_EQ(registry->begin(value,wrong).outcome,StoreOutcome::conflict);
    EXPECT_EQ(get(root.path/"registry.json"),before);
    for (unsigned i=1;i<config_branch_job_limit;++i) { EXPECT_EQ(registry->begin(plan(50+i*10),context).outcome,StoreOutcome::saved); }
    EXPECT_EQ(registry->begin(plan(99),context).outcome,StoreOutcome::capacity);
}
TEST_F(BranchRegistry, ResetBarrierIsDurableAndHistoricalEpochReuseCannotReviveJobs) {
    const auto value=plan(); const auto imported=import(value);
    ASSERT_EQ(registry->prepared(value.operation_id,imported,limits).outcome,StoreOutcome::saved);
    reset(300,301); ASSERT_EQ(registry->view()->reset_generation,2U);
    EXPECT_FALSE(config_branch_job_eligible(*registry->view(),registry->view()->jobs[0]));
    // Reuse the very first epoch as a later reset operation. Counter fencing
    // must keep the old prepared snapshot permanently ineligible.
    reset(101,402); ASSERT_EQ(registry->view()->reset_generation,3U);
    EXPECT_EQ(registry->view()->reset_epoch,registry->view()->jobs[0].reset_epoch);
    EXPECT_FALSE(config_branch_job_eligible(*registry->view(),registry->view()->jobs[0]));
    registry.reset(); make(); ASSERT_EQ(registry->open().outcome,StoreOutcome::loaded);
    EXPECT_FALSE(config_branch_job_eligible(*registry->view(),registry->view()->jobs[0]));
}
TEST_F(BranchRegistry, PendingBarrierBlocksPrepareAndCannotClearFromForgedReset) {
    const auto value=plan(); const ConfigBranchBarrier barrier{identifier(40),identifier(300),source->current()->version,context};
    ASSERT_EQ(registry->fence_reset(barrier).outcome,StoreOutcome::saved);
    EXPECT_EQ(registry->begin(value,context).outcome,StoreOutcome::maintenance);
    ConfigResetRecord wrong; wrong.operation_id=barrier.operation_id; wrong.expected=barrier.expected;
    wrong.target=barrier.expected; wrong.target.config_epoch=identifier(999); wrong.phase=ResetPhase::completed;
    EXPECT_EQ(registry->complete_reset(wrong).outcome,StoreOutcome::conflict); // Context was not the admitted operation.
    registry.reset(); make(); ASSERT_EQ(registry->open().outcome,StoreOutcome::loaded); ASSERT_TRUE(registry->view()->barrier);
}
TEST_F(BranchRegistry, CodecRejectsUnknownDuplicateTypesVersionsAndOversize) {
    const auto original=get(root.path/"registry.json"); const auto good=J::parse(original);
    auto bad=good; bad["unexpected"]=1; EXPECT_FALSE(decode_config_branch_registry(bad.dump()));
    for (const J& value:{J(true),J(2),J("1")}) { bad=good; bad["format_version"]=value; EXPECT_FALSE(decode_config_branch_registry(bad.dump())); }
    bad=good; bad["revision"]="01"; EXPECT_FALSE(decode_config_branch_registry(bad.dump()));
    bad=good; bad["reset_generation"]="18446744073709551616"; EXPECT_FALSE(decode_config_branch_registry(bad.dump()));
    auto duplicate=original; duplicate.insert(1,"\"revision\":\"2\","); EXPECT_FALSE(decode_config_branch_registry(duplicate));
    EXPECT_FALSE(decode_config_branch_registry(std::string(config_branch_registry_max_bytes+1,' ')));
    EXPECT_FALSE(decode_config_branch_registry(std::string(40,'[')+"0"+std::string(40,']')));
    EXPECT_FALSE(decode_config_branch_registry(std::string("\xef\xbb\xbf")+original));
    bad=good; bad["source"]["extra"]=0; EXPECT_FALSE(decode_config_branch_registry(bad.dump()));
}
TEST_F(BranchRegistry, PreparedInspectionUsesNoRecoveryWritesAndHonorsCancellation) {
    const auto value=plan(); const auto imported=import(value); ASSERT_EQ(imported.outcome,StoreOutcome::saved);
    target.reset(); auto observe=std::make_shared<FaultControl>();
    observe->observe=[](auto method,auto,bool) { if (method!="read" && method!="list" && method!="check") { throw std::runtime_error("verification wrote data"); } };
    FileConfigStore verifier(std::make_unique<FaultFiles>(files(to.path),observe),limits);
    const auto result=verifier.inspect_prepared_branch(*config_branch_target_version(value,"local"));
    ASSERT_TRUE(result.inventory); EXPECT_EQ(result.inventory->inventory_sha256,imported.destination->inventory_sha256);
    std::stop_source stop; stop.request_stop(); FileOperation op; op.stop=stop.get_token();
    EXPECT_EQ(verifier.inspect_prepared_branch(*config_branch_target_version(value,"local"),op).outcome,StoreOutcome::cancelled);
}
class RegistryFault : public BranchRegistry,public ::testing::WithParamInterface<unsigned> {};
TEST_F(BranchRegistry, MaintenanceSurvivesReopenAndExactReleaseDoesNotDowngrade) {
    const auto value=plan();
    ASSERT_EQ(registry->hold_source(1,value,context).outcome,StoreOutcome::saved);
    ASSERT_TRUE(registry->view()->maintenance); EXPECT_TRUE(registry->view()->jobs.empty());
    const auto held=get(root.path/"registry.json");
    EXPECT_EQ(registry->hold_source(1,value,context).outcome,StoreOutcome::loaded);
    EXPECT_EQ(get(root.path/"registry.json"),held);
    registry.reset();make();ASSERT_EQ(registry->open().outcome,StoreOutcome::loaded);
    EXPECT_TRUE(config_branch_maintenance_matches(*registry->view()->maintenance,value));
    EXPECT_EQ(registry->begin(plan(70),context).outcome,StoreOutcome::maintenance);
    EXPECT_EQ(registry->fence_reset({identifier(40),identifier(300),value.expected_source,context}).outcome,StoreOutcome::maintenance);
    const auto imported=import(value);ASSERT_EQ(imported.outcome,StoreOutcome::saved);
    ASSERT_EQ(registry->prepared(value.operation_id,imported,limits).outcome,StoreOutcome::saved);
    auto released_context=context;released_context.trace_id=identifier(600);
    ASSERT_EQ(registry->release_source(value,identifier(601),released_context).outcome,StoreOutcome::saved);
    const auto released=get(root.path/"registry.json");
    EXPECT_EQ(registry->release_source(value,identifier(601),released_context).outcome,StoreOutcome::loaded);
    EXPECT_EQ(get(root.path/"registry.json"),released); EXPECT_EQ(registry->view()->format_version,2U);
    EXPECT_EQ(registry->hold_source(1,value,context).outcome,StoreOutcome::conflict);
    reset(300,301);EXPECT_EQ(registry->view()->format_version,2U);
    registry.reset();make();ASSERT_EQ(registry->open().outcome,StoreOutcome::loaded);
    ASSERT_TRUE(registry->view()->maintenance->release);
}
TEST_F(BranchRegistry, MaintenanceCasAndPrincipalAndPlanAreBound) {
    const auto value=plan();
    EXPECT_EQ(registry->hold_source(2,value,context).outcome,StoreOutcome::conflict);
    ASSERT_EQ(registry->hold_source(1,value,context).outcome,StoreOutcome::saved);
    const auto before=get(root.path/"registry.json");
    auto wrong=value;wrong.job_id=identifier(999);
    EXPECT_EQ(registry->hold_source(1,wrong,context).outcome,StoreOutcome::conflict);
    EXPECT_EQ(registry->release_source(wrong,identifier(601),context).outcome,StoreOutcome::conflict);
    auto actor=context;actor.actor_id=identifier(900);
    EXPECT_EQ(registry->release_source(value,identifier(601),actor).outcome,StoreOutcome::conflict);
    EXPECT_EQ(registry->release_source(value,value.operation_id,context).outcome,StoreOutcome::invalid_input);
    EXPECT_EQ(get(root.path/"registry.json"),before);
    ASSERT_EQ(registry->release_source(value,identifier(601),context).outcome,StoreOutcome::saved);
    EXPECT_EQ(registry->release_source(value,identifier(602),context).outcome,StoreOutcome::conflict);
    ASSERT_EQ(registry->hold_source(registry->view()->revision,plan(70),context).outcome,StoreOutcome::saved);
    ASSERT_EQ(registry->release_source(plan(70),identifier(603),context).outcome,StoreOutcome::saved);
    // Delayed first request cannot re-establish a previously released hold.
    EXPECT_EQ(registry->hold_source(1,value,context).outcome,StoreOutcome::conflict);
}
TEST_F(BranchRegistry, MaintenanceCodecIsClosedAndResetGenerationCannotBeForged) {
    ASSERT_EQ(registry->hold_source(1,plan(),context).outcome,StoreOutcome::saved);
    const auto raw=get(root.path/"registry.json");const auto good=J::parse(raw);
    ASSERT_EQ(encode_config_branch_registry(*decode_config_branch_registry(raw)),raw);
    for(unsigned i=0;i<8;++i) { auto bad=good;
        if(i==0){bad["maintenance"]["extra"]=0;}if(i==1){bad["maintenance"]["reset_generation"]="2";}
        if(i==2){bad["maintenance"]["reset_epoch"]=identifier(999);}if(i==3){bad["maintenance"]["branch_id"]=identifier(999);}
        if(i==4){bad["maintenance"]["release"]=false;}if(i==5){bad["format_version"]=1;}
        if(i==6){bad.erase("maintenance");}if(i==7){bad["maintenance"]["expected"]["revision"]="01";}
        EXPECT_FALSE(decode_config_branch_registry(bad.dump()))<<i;
    }
}
TEST_F(BranchRegistry, MaintenancePostReplaceCancellationRequiresActualReopen) {
    bool live=true,triggered=false;
    faults->observe=[&](auto method,auto,bool after){if(method=="replace"&&after){triggered=true;live=false;}};
    FileOperation operation;operation.admitted=[](const void* p)noexcept{return *static_cast<const bool*>(p);};operation.admission_context=&live;
    EXPECT_EQ(registry->hold_source(1,plan(),context,operation).outcome,StoreOutcome::commit_indeterminate);
    ASSERT_TRUE(triggered);EXPECT_FALSE(registry->view());faults->observe={};
    registry.reset();make();ASSERT_EQ(registry->open().outcome,StoreOutcome::loaded);
    ASSERT_TRUE(registry->view()->maintenance);EXPECT_FALSE(registry->view()->maintenance->release);
}
TEST_P(RegistryFault, UncertainPublicationRequiresReloadAndNeverPromotesTemporaryFiles) {
    const auto index=GetParam(); const std::array methods{"write","replace","sync"}; const auto method=methods[index/2]; const bool after=index%2!=0;
    bool injected=false; faults->fault=[&](auto observed,auto,bool committed)->std::optional<FileError> {
        if (!injected && observed==method && committed==after) { injected=true; return FileError::io; } return {};
    };
    const auto result=registry->begin(plan(),context); EXPECT_TRUE(injected);
    EXPECT_NE(result.outcome,StoreOutcome::saved);
    if (index>=2) { EXPECT_EQ(result.outcome,StoreOutcome::commit_indeterminate); EXPECT_FALSE(registry->view()); }
    faults->fault={}; registry.reset(); make(); const auto opened=registry->open(); ASSERT_EQ(opened.outcome,StoreOutcome::loaded);
    EXPECT_EQ(opened.state->jobs.size(),index>=3?1U:0U); // replace-after and both sync failures survived.
    if (!opened.state->jobs.empty()) { EXPECT_FALSE(opened.state->jobs.front().prepared); }
}
INSTANTIATE_TEST_SUITE_P(Boundaries,RegistryFault,::testing::Range(0U,6U));
TEST_P(RegistryFault, HoldAndReleaseUncertaintyAreRecoveredFromMainFileOnly) {
    const auto index=GetParam();const std::array methods{"write","replace","sync"};const auto method=methods[index/2];const bool after=index%2!=0;
    const auto value=plan();
    for(bool releasing:{false,true}) {
        bool injected=false;faults->fault=[&](auto observed,auto,bool committed)->std::optional<FileError>{
            if(!injected&&observed==method&&committed==after){injected=true;return FileError::io;}return {};
        };
        const auto result=releasing?registry->release_source(value,identifier(601),context):registry->hold_source(1,value,context);
        ASSERT_TRUE(injected);EXPECT_NE(result.outcome,StoreOutcome::saved);faults->fault={};
        registry.reset();make();const auto opened=registry->open();ASSERT_EQ(opened.outcome,StoreOutcome::loaded);
        if(releasing){ASSERT_TRUE(opened.state->maintenance);EXPECT_EQ(opened.state->maintenance->release.has_value(),index>=3);}
        else {
            EXPECT_EQ(opened.state->maintenance.has_value(),index>=3);
            if(!opened.state->maintenance){ASSERT_EQ(registry->hold_source(1,value,context).outcome,StoreOutcome::saved);}
        }
    }
}
} // namespace
