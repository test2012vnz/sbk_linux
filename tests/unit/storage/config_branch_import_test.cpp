#include <sbk_edge/storage/config_branch.hpp>
#include <sbk_edge/storage/config_reset.hpp>
#include "support/durable_test_support.hpp"
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <openssl/evp.h>
#include <array>
#include <map>
#include <stop_token>

namespace {
using namespace file_test;
using namespace sbk::edge::storage;
using Json=nlohmann::json;
using Disk=std::map<std::string,std::string>;
std::string hash(std::string_view bytes) {
    std::array<unsigned char,32> output{}; unsigned count=0;
    if (EVP_Digest(bytes.data(),bytes.size(),output.data(),&count,EVP_sha256(),nullptr)!=1 || count!=output.size()) {
        throw std::runtime_error("fixture hash failed");
    }
    constexpr char digits[]="0123456789abcdef"; std::string result(64,'0');
    for (std::size_t i=0;i<output.size();++i) { result[2*i]=digits[output[i]>>4U]; result[2*i+1]=digits[output[i]&15U]; }
    return result;
}
Disk snapshot(const std::filesystem::path& root) {
    Disk result;
    for (const auto& file:std::filesystem::recursive_directory_iterator(root)) {
        if (file.is_regular_file()) { result.emplace(file.path().lexically_relative(root).string(),get(file.path())); }
    }
    return result;
}
class ConfigBranchImport : public ::testing::Test {
protected:
    TempRoot from,to;
    std::shared_ptr<FaultControl> target_fault=std::make_shared<FaultControl>();
    std::unique_ptr<FileConfigStore> source,target;
    ChangeContext change{identifier(501),ChangeSource::service,identifier(502)};
    FileConfigCandidate candidate(unsigned number=1,bool large=false) {
        Json site{{"value",number}};
        if (large) { site["samples"]=Json::array(); for (unsigned i=0;i<512;++i) { site["samples"].push_back(std::string(250,'x')); } }
        return {std::string(64,'a'),{{"site.json","lab.site","1",site.dump()},
            {"network.json","lab.network","1",R"({"enabled":false})"}}};
    }
    void initialize(bool large=false,unsigned bindings=1,std::size_t destination_generations=8,bool audited=true) {
        source=std::make_unique<FileConfigStore>(files(from.path));
        const auto initialized=audited?
            source->initialize_audited("local",identifier(1),identifier(2),candidate(1,large),identifier(3),change):
            source->initialize("local",identifier(1),identifier(2),candidate(1,large),identifier(3));
        if (initialized.outcome!=StoreOutcome::saved) {
            throw std::runtime_error("source init failed");
        }
        if (source->mark_confirmed(source->current()->version).outcome!=StoreOutcome::saved) { throw std::runtime_error("source confirm failed"); }
        const auto committed=audited?source->commit_audited(candidate(2,large),source->current()->version,identifier(4),change):
            source->commit(candidate(2,large),source->current()->version,identifier(4));
        if (committed.outcome!=StoreOutcome::saved) {
            throw std::runtime_error("source history failed");
        }
        const auto binding=Json::parse(get(from.path/"bindings/local.json"));
        for (unsigned i=1;i<bindings;++i) {
            auto extra=binding; const auto name="port-"+std::to_string(i); extra["binding_id"]=name;
            put(from.path/"bindings"/(name+".json"),extra.dump(2)+'\n');
        }
        StoreLimits limits; limits.retained_generations=destination_generations;
        target=std::make_unique<FileConfigStore>(std::make_unique<FaultFiles>(files(to.path),target_fault),limits);
    }
    ConfigBranchForkPlan plan() {
        const auto scanned=source->inspect_storage(source->current()->version);
        if (!scanned.inventory) { throw std::runtime_error("source inventory failed"); }
        const auto& inventory=*scanned.inventory;
        ConfigBranchForkPlan value{identifier(14),identifier(15),"manager.config","single-root-to-branches-v1",std::string(64,'b'),
            identifier(10),source->current()->version,inventory.inventory_sha256,inventory.control.format_version,{},
            identifier(11),identifier(12),identifier(13),{}};
        if (inventory.reset) {
            value.completed_reset=ConfigBranchResetAnchor{source->reset_state()->completed->operation_id,inventory.reset->raw_sha256,1};
        }
        unsigned index=200;
        for (const auto& binding:inventory.bindings) {
            const auto generation=std::find_if(inventory.generations.begin(),inventory.generations.end(),
                [&](const auto& row){return row.generation_id==binding.active.generation_id;});
            if (generation==inventory.generations.end()) { throw std::runtime_error("source generation missing"); }
            value.bindings.push_back({binding.binding_id,binding.active.revision,binding.active.generation_id,
                identifier(index++),generation->hardware_profile_digest,generation->content_digest});
        }
        return value;
    }
};
TEST_F(ConfigBranchImport, CopiesActualDocumentsPreservesParentAndRejectsStaleCas) {
    initialize(); const auto fork=plan(); const auto before=snapshot(from.path); const auto original=source->current();
    const auto result=source->prepare_branch(*target,fork,change);
    ASSERT_EQ(result.outcome,StoreOutcome::saved); ASSERT_TRUE(result.destination);
    EXPECT_EQ(snapshot(from.path),before); EXPECT_EQ(source->current(),original);
    EXPECT_NE(result.source_root,result.target_root); EXPECT_EQ(result.plan_sha256.size(),64U);
    EXPECT_GT(result.reserved_bytes,0U); EXPECT_EQ(result.destination->control.format_version,2U);
    EXPECT_EQ(target->current()->files,source->current()->files);
    EXPECT_EQ(target->current()->version,*config_branch_target_version(fork,"local"));
    EXPECT_FALSE(target->retention_view()->confirmed); EXPECT_TRUE(target->retention_view()->pins.empty());
    EXPECT_EQ(target->operation_status(identifier(3)).outcome,StoreOutcome::not_initialized);
    EXPECT_EQ(target->operation_status(identifier(4)).outcome,StoreOutcome::not_initialized);
    const auto operations=Json::parse(get(to.path/"operations.json")); EXPECT_TRUE(operations.at("entries").empty());
    EXPECT_EQ(target->commit_audited(candidate(3),fork.expected_source,identifier(90),change).outcome,StoreOutcome::conflict);
    EXPECT_EQ(target->commit_audited(candidate(3),target->current()->version,identifier(91),change).outcome,StoreOutcome::saved);
    EXPECT_EQ(snapshot(from.path),before);
    target.reset(); FileConfigStore reopened(files(to.path));
    EXPECT_EQ(reopened.open("local").outcome,StoreOutcome::loaded); EXPECT_EQ(reopened.current()->version.revision,2U);
}
TEST_F(ConfigBranchImport, EightBindingsLargeDocumentsUseBoundedChunksAndHaveRoomForNextCommit) {
    initialize(true,8,16); const auto fork=plan(); const auto before=snapshot(from.path);
    const auto result=source->prepare_branch(*target,fork,change);
    ASSERT_EQ(result.outcome,StoreOutcome::saved); ASSERT_TRUE(result.destination);
    EXPECT_EQ(result.destination->bindings.size(),8U); EXPECT_EQ(result.destination->generations.size(),8U);
    EXPECT_EQ(target_fault->maximum_reserved_chunk,reserved_chunk_bytes);
    EXPECT_EQ(snapshot(from.path),before);
    EXPECT_EQ(target->commit_audited(candidate(3),target->current()->version,identifier(92),change).outcome,StoreOutcome::saved);
    const auto scanned=target->inspect_storage(target->current()->version);
    ASSERT_TRUE(scanned.inventory); EXPECT_EQ(scanned.inventory->generations.size(),9U);
    EXPECT_TRUE(summarize_config_inventory(*scanned.inventory));
}
TEST_F(ConfigBranchImport, DistinctBindingsCopyTheirOwnActiveGeneration) {
    initialize(false,2);
    auto secondary=Json::parse(get(from.path/"bindings/port-1.json"));
    secondary["active"]=secondary.at("confirmed");
    put(from.path/"bindings/port-1.json",secondary.dump(2)+'\n');
    const auto fork=plan(); const auto before_version=source->current()->version;
    const auto before=snapshot(from.path);
    ASSERT_EQ(source->prepare_branch(*target,fork,change).outcome,StoreOutcome::saved);
    EXPECT_EQ(source->current()->version,before_version); EXPECT_EQ(snapshot(from.path),before);
    EXPECT_EQ(Json::parse(get(to.path/"generations"/target->current()->version.generation_id/"site.json"))["value"],2);
    ASSERT_EQ(target->open("port-1").outcome,StoreOutcome::loaded);
    EXPECT_EQ(Json::parse(get(to.path/"generations"/target->current()->version.generation_id/"site.json"))["value"],1);
    EXPECT_EQ(target->current()->version,*config_branch_target_version(fork,"port-1"));
    EXPECT_FALSE(target->retention_view()->confirmed); EXPECT_EQ(source->current()->version,before_version);
}
TEST_F(ConfigBranchImport, LegacyFormatOneIsImportedAsNewAuditedStoreWithoutChangingSource) {
    initialize(false,1,8,false); const auto fork=plan(); const auto before_version=source->current()->version;
    ASSERT_EQ(fork.source_store_format,1U); const auto before=snapshot(from.path);
    const auto imported=source->prepare_branch(*target,fork,change);
    ASSERT_EQ(imported.outcome,StoreOutcome::saved); ASSERT_TRUE(imported.destination);
    EXPECT_EQ(imported.destination->control.format_version,2U);
    EXPECT_EQ(target->current()->metadata_format,2U); EXPECT_EQ(target->current()->change_context,change);
    EXPECT_EQ(snapshot(from.path),before); EXPECT_EQ(source->current()->version,before_version);
    EXPECT_EQ(source->current()->metadata_format,1U);
}
TEST_F(ConfigBranchImport, FullGenerationCapacityIsRejectedBeforeDestinationMutation) {
    initialize(false,8); const auto fork=plan(); const auto before=snapshot(from.path),empty=snapshot(to.path);
    EXPECT_EQ(source->prepare_branch(*target,fork,change).outcome,StoreOutcome::capacity);
    EXPECT_EQ(snapshot(from.path),before); EXPECT_EQ(snapshot(to.path),empty);
    TempRoot bad; StoreLimits limits; limits.retained_generations=file_config_max_generations+1;
    EXPECT_THROW(FileConfigStore(files(bad.path),limits),std::invalid_argument);
}
TEST_F(ConfigBranchImport, PlanMismatchAndUnsupportedConverterDoNotWriteDestination) {
    initialize(); const auto good=plan(); const auto empty=snapshot(to.path),before=snapshot(from.path);
    for (unsigned scenario=0;scenario<5;++scenario) {
        auto fork=good;
        if (scenario==0) { fork.source_inventory_sha256=std::string(64,'c'); }
        if (scenario==1) { fork.bindings[0].content_sha256=std::string(64,'c'); }
        if (scenario==2) { fork.migration_id="unknown"; }
        if (scenario==3) { fork.owner_id="another-owner"; }
        if (scenario==4) { fork.expected_source.store_id=identifier(500); }
        EXPECT_NE(source->prepare_branch(*target,fork,change).outcome,StoreOutcome::saved);
        EXPECT_EQ(snapshot(to.path),empty); EXPECT_EQ(snapshot(from.path),before);
    }
    EXPECT_EQ(source->prepare_branch(*source,good,change).outcome,StoreOutcome::invalid_input);
    EXPECT_EQ(snapshot(from.path),before);
}
TEST_F(ConfigBranchImport, MissingBindingIsRejectedEvenIfActiveBindingStillMatches) {
    initialize(false,2); auto fork=plan(); fork.bindings.erase(std::remove_if(fork.bindings.begin(),fork.bindings.end(),
        [](const auto& row){return row.binding_id!="local";}),fork.bindings.end());
    const auto empty=snapshot(to.path);
    EXPECT_EQ(source->prepare_branch(*target,fork,change).outcome,StoreOutcome::conflict);
    EXPECT_EQ(snapshot(to.path),empty);
}
TEST_F(ConfigBranchImport, CancellationBeforePrepareOrBetweenChunksNeverReturnsPrepared) {
    for (const bool during:{false,true}) {
        initialize(true); const auto fork=plan(); const auto before=snapshot(from.path);
        std::stop_source stop;
        if (during) { target_fault->observe=[&](auto method,auto,bool after){if (method=="reserved_append" && after) { stop.request_stop(); }}; }
        else { stop.request_stop(); }
        FileOperation operation; operation.stop=stop.get_token();
        const auto result=source->prepare_branch(*target,fork,change,operation);
        EXPECT_EQ(result.outcome,StoreOutcome::cancelled); EXPECT_FALSE(result.destination);
        EXPECT_NE(target->state(),StoreState::ready); EXPECT_EQ(snapshot(from.path),before);
        target.reset(); source.reset(); target_fault->observe={};
        // Each scenario uses a fresh destination, never retries a partial root.
        for (const auto& name:{from.path,to.path}) {
            for (const auto& item:std::filesystem::directory_iterator(name)) { std::filesystem::remove_all(item.path()); }
        }
    }
}
TEST_F(ConfigBranchImport, FaultsBeforeAndAfterStorageBoundariesKeepSourceIntact) {
    for (const auto method:{"mkdir","reserve","reserved_append","reserved_finish","sync","read"}) {
        for (const bool after:{false,true}) {
            initialize(); const auto fork=plan(); const auto before=snapshot(from.path); bool injected=false;
            target_fault->fault=[&](auto observed,auto,bool committed)->std::optional<FileError> {
                if (!injected && observed==method && committed==after) { injected=true; return FileError::io; }
                return {};
            };
            const auto result=source->prepare_branch(*target,fork,change);
            EXPECT_TRUE(injected)<<method<<after; EXPECT_NE(result.outcome,StoreOutcome::saved)<<method<<after;
            EXPECT_FALSE(result.destination); EXPECT_EQ(snapshot(from.path),before); EXPECT_EQ(source->state(),StoreState::ready);
            EXPECT_NE(target->state(),StoreState::ready);
            target.reset(); source.reset(); target_fault->fault={};
            for (const auto& name:{from.path,to.path}) {
                for (const auto& item:std::filesystem::directory_iterator(name)) { std::filesystem::remove_all(item.path()); }
            }
        }
    }
}
TEST_F(ConfigBranchImport, SourceTamperDuringCopyIsCaughtBeforePreparedResult) {
    initialize(); const auto fork=plan(); bool tampered=false;
    target_fault->observe=[&](auto method,auto,bool after) {
        if (!tampered && method=="reserved_append" && after) {
            tampered=true; put(from.path/"generations"/fork.expected_source.generation_id/"site.json","{}\n");
        }
    };
    const auto result=source->prepare_branch(*target,fork,change);
    EXPECT_TRUE(tampered); EXPECT_NE(result.outcome,StoreOutcome::saved); EXPECT_FALSE(result.destination);
    EXPECT_NE(target->state(),StoreState::ready); EXPECT_EQ(source->state(),StoreState::recovery_required);
}
TEST_F(ConfigBranchImport, ReadbackStopsAtFirstFileBoundaryWithoutOpenRecovery) {
    initialize(); const auto fork=plan(); const auto before=snapshot(from.path);
    std::stop_source stop; unsigned reads=0;
    target_fault->observe=[&](auto method,auto,bool after) {
        if (method=="read" && !after) { ++reads; }
        if (method=="read" && after) { stop.request_stop(); }
    };
    FileOperation operation; operation.stop=stop.get_token();
    const auto result=source->prepare_branch(*target,fork,change,operation);
    EXPECT_EQ(result.outcome,StoreOutcome::cancelled); EXPECT_FALSE(result.destination);
    EXPECT_EQ(reads,1U); EXPECT_EQ(snapshot(from.path),before); EXPECT_FALSE(target->current());
    EXPECT_NE(target->state(),StoreState::ready);
}
TEST_F(ConfigBranchImport, CoherentButUnexpectedManifestIdentityCannotBecomePrepared) {
    initialize(); const auto fork=plan(); const auto before=snapshot(from.path); bool tampered=false;
    target_fault->observe=[&](auto method,auto,bool after) {
        if (!tampered && method=="reserved_finish" && after) {
            tampered=true;
            const auto manifest_path=to.path/"generations"/fork.bindings.front().target_generation_id/"manifest.json";
            auto manifest=Json::parse(get(manifest_path)); manifest["operation_id"]=identifier(901);
            const auto bytes=manifest.dump(2)+'\n'; put(manifest_path,bytes);
            const auto binding_path=to.path/"bindings/local.json";
            auto binding=Json::parse(get(binding_path)); binding["active"]["manifest_sha256"]=hash(bytes);
            put(binding_path,binding.dump(2)+'\n');
        }
    };
    const auto result=source->prepare_branch(*target,fork,change);
    EXPECT_TRUE(tampered); EXPECT_EQ(result.outcome,StoreOutcome::recovery_required); EXPECT_FALSE(result.destination);
    EXPECT_EQ(snapshot(from.path),before); EXPECT_EQ(source->state(),StoreState::ready); EXPECT_FALSE(target->current());
}
TEST_F(ConfigBranchImport, PendingAndCompletedResetCannotBeSilentlyDowngraded) {
    initialize(); const auto before_reset=plan();
    const ConfigResetPlan reset{source->current()->version,identifier(600),change,identifier(601),candidate(0),
        std::string(64,'c'),{"local"},{"config_store"}};
    ASSERT_EQ(source->prepare_reset(reset).outcome,ResetOutcome::pending);
    const auto empty=snapshot(to.path);
    EXPECT_EQ(source->prepare_branch(*target,before_reset,change).outcome,StoreOutcome::maintenance);
    for (unsigned step=0;step<24 && source->reset_state()->pending;++step) {
        const auto advanced=source->advance_reset(reset.operation_id);
        ASSERT_TRUE(advanced.outcome==ResetOutcome::pending || advanced.outcome==ResetOutcome::completed);
    }
    ASSERT_FALSE(source->reset_state()->pending);
    const auto completed=plan(); ASSERT_EQ(completed.source_store_format,3U); ASSERT_TRUE(completed.completed_reset);
    EXPECT_EQ(source->prepare_branch(*target,completed,change).outcome,StoreOutcome::unsupported);
    EXPECT_EQ(snapshot(to.path),empty);
}
TEST_F(ConfigBranchImport, CompleteRecoveryReestablishesReservationWithoutCreatingOrWritingPayload) {
    initialize(false,2); const auto fork=plan(); const auto parent=snapshot(from.path);
    ASSERT_EQ(source->prepare_branch(*target,fork,change).outcome,StoreOutcome::saved);
    const auto bytes=snapshot(to.path); target.reset();
    target=std::make_unique<FileConfigStore>(std::make_unique<FaultFiles>(files(to.path),target_fault));
    unsigned confirms=0;
    target_fault->observe=[&](auto method,auto,bool after) {
        if (method=="write"||method=="reserved_append"||method=="mkdir"||method=="reserve") { throw std::runtime_error("recovery rewrote data"); }
        if (method=="confirm_existing"&&after) { ++confirms; }
    };
    const auto recovered=source->recover_prepared_branch(*target,fork,change);
    ASSERT_EQ(recovered.outcome,StoreOutcome::saved); EXPECT_TRUE(recovered.recovered); EXPECT_EQ(confirms,1U);
    EXPECT_EQ(snapshot(from.path),parent); EXPECT_EQ(snapshot(to.path),bytes);
}
TEST_F(ConfigBranchImport, PartialOrChangedSourceCannotBeRecoveredAndTargetIsNotRepaired) {
    initialize(); const auto fork=plan(); ASSERT_EQ(source->prepare_branch(*target,fork,change).outcome,StoreOutcome::saved);
    target.reset(); std::filesystem::remove(to.path/"generations"/fork.bindings[0].target_generation_id/"site.json");
    const auto before=snapshot(to.path); target=std::make_unique<FileConfigStore>(std::make_unique<FaultFiles>(files(to.path),target_fault));
    bool allocated=false; target_fault->observe=[&](auto method,auto,bool){if(method=="confirm_existing") { allocated=true; }};
    EXPECT_NE(source->recover_prepared_branch(*target,fork,change).outcome,StoreOutcome::saved);
    EXPECT_FALSE(allocated); EXPECT_EQ(snapshot(to.path),before);
    target.reset(); target=std::make_unique<FileConfigStore>(std::make_unique<FaultFiles>(files(to.path),target_fault));
    ASSERT_EQ(source->commit_audited(candidate(3),source->current()->version,identifier(900),change).outcome,StoreOutcome::saved);
    EXPECT_EQ(source->recover_prepared_branch(*target,fork,change).outcome,StoreOutcome::conflict);
    EXPECT_FALSE(allocated); EXPECT_EQ(snapshot(to.path),before);
}
} // namespace
