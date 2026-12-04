#include <sbk_edge/storage/config_branch_selection.hpp>
#include "support/durable_test_support.hpp"
#include <nlohmann/json.hpp>
#include <gtest/gtest.h>
#include <limits>

namespace {
using namespace sbk::edge::storage;
using namespace file_test;
using J=nlohmann::json;
ConfigBranchSelections selection() {
    return {identifier(1),identifier(2),1,{{"A",std::string(64,'a'),0,{}, {},identifier(3),identifier(4),1,
        {identifier(5),"local",identifier(6),1,identifier(7)}, {}}}};
}
TEST(BranchSelectionCodec, ClosedCanonicalRoundTripAndRawDigest) {
    auto state=selection();const auto raw=encode_config_branch_selections(state);ASSERT_TRUE(raw);
    const auto parsed=parse_config_branch_selections(*raw);ASSERT_TRUE(parsed.document);
    EXPECT_EQ(parsed.document->selections(),state);EXPECT_EQ(encode_config_branch_selections(parsed.document->selections()),raw);
    EXPECT_EQ(parsed.document->bytes(),*raw);EXPECT_EQ(parsed.document->sha256().size(),64U);
    const auto spaced=parse_config_branch_selections(*raw+" ");ASSERT_TRUE(spaced.document);
    EXPECT_NE(spaced.document->sha256(),parsed.document->sha256());
    state.revision=std::numeric_limits<std::uint64_t>::max();state.slots[0].initial_version.revision=state.revision;
    const auto large=encode_config_branch_selections(state);ASSERT_TRUE(large);ASSERT_TRUE(parse_config_branch_selections(*large).document);
}
TEST(BranchSelectionCodec, RejectsDuplicateUnknownWrongTypesNoncanonicalCountersAndBadContext) {
    const auto raw=*encode_config_branch_selections(selection());const auto j=J::parse(raw);
    for(unsigned i=0;i<12;++i){auto bad=j;
        if(i==0){bad["extra"]=true;}if(i==1){bad["revision"]=1;}if(i==2){bad["revision"]="01";}
        if(i==3){bad["revision"]="18446744073709551616";}if(i==4){bad["slots"].push_back(bad["slots"][0]);}
        if(i==5){bad["slots"][0]["install_generation"]="1";}if(i==6){bad["slots"][0]["prepared"]={{"operation_id",identifier(9)},{"plan_sha256",std::string(64,'b')}};}
        if(i==7){bad["slots"][0]["initial_version"]["binding_id"]="_local";}if(i==8){bad["slots"][0]["reset_generation"]="0";}
        if(i==9){bad["slots"][0]["branch_id"]="../bad";}if(i==10){bad["slots"]=J::array();}if(i==11){bad["version"]=1.0;}
        SCOPED_TRACE(i);EXPECT_FALSE(parse_config_branch_selections(bad.dump()).document);
    }
    EXPECT_FALSE(parse_config_branch_selections("{\"revision\":\"1\","+raw.substr(1)).document);
    EXPECT_FALSE(parse_config_branch_selections("\xef\xbb\xbf"+raw).document);
    EXPECT_FALSE(parse_config_branch_selections(raw+std::string(1,'\0')).document);
    EXPECT_FALSE(parse_config_branch_selections(std::string(config_branch_selection_max_bytes+1,' ')).document);
}
class BranchSelectionStore : public ::testing::Test {
protected:
    TempRoot root;std::shared_ptr<FaultControl> faults=std::make_shared<FaultControl>();
    std::unique_ptr<ConfigBranchSelectionStore> store;
    void make(std::uint64_t floor=64U*1024U){store=std::make_unique<ConfigBranchSelectionStore>(std::make_unique<FaultFiles>(files(root.path),faults),floor);}
    void SetUp() override {make();}
};
TEST_F(BranchSelectionStore, DurablePublicationRestartCasAndNoIdentityChange) {
    EXPECT_EQ(store->open().outcome,StoreOutcome::not_initialized);
    auto state=selection();const auto saved=store->commit(0,state);ASSERT_EQ(saved.outcome,StoreOutcome::saved);ASSERT_TRUE(saved.document);
    const auto held=saved.document;store.reset();make();const auto loaded=store->open();ASSERT_EQ(loaded.outcome,StoreOutcome::loaded);
    EXPECT_EQ(loaded.document->sha256(),held->sha256());EXPECT_EQ(store->commit(0,state).outcome,StoreOutcome::conflict);
    state.revision=2;state.selection_id=identifier(99);EXPECT_EQ(store->commit(1,state).outcome,StoreOutcome::invalid_input);
    state.selection_id=identifier(1);ASSERT_EQ(store->commit(1,state).outcome,StoreOutcome::saved);
    EXPECT_EQ(held->selections().revision,1U);
}
TEST_F(BranchSelectionStore, RenameAndSyncUncertaintyRequireActualReload) {
    ASSERT_EQ(store->commit(0,selection()).outcome,StoreOutcome::saved);
    bool fired=false;faults->fault=[&](auto method,auto,bool after)->std::optional<FileError>{
        if(!fired&&method=="replace"&&after){fired=true;return FileError::io;}return {};
    };
    auto state=selection();state.revision=2;const auto uncertain=store->commit(1,state);ASSERT_TRUE(fired);
    EXPECT_EQ(uncertain.outcome,StoreOutcome::commit_indeterminate);EXPECT_FALSE(uncertain.document);
    faults->fault={};EXPECT_EQ(store->open().document->selections().revision,2U);
    fired=false;faults->fault=[&](auto method,auto,bool after)->std::optional<FileError>{
        if(method=="replace"&&after){fired=true;}if(fired&&method=="sync"&&!after){return FileError::io;}return {};
    };
    state.revision=3;EXPECT_EQ(store->commit(2,state).outcome,StoreOutcome::commit_indeterminate);
    faults->fault={};ASSERT_TRUE(store->open().document);EXPECT_EQ(store->open().document->selections().revision,3U);
}
TEST_F(BranchSelectionStore, QuotaTemporaryBoundAndUnknownNamespaceDoNotPublish) {
    store.reset();make(std::numeric_limits<std::uint64_t>::max());EXPECT_EQ(store->commit(0,selection()).outcome,StoreOutcome::capacity);
    EXPECT_FALSE(std::filesystem::exists(root.path/"selection.json"));store.reset();make();
    for(unsigned i=1;i<=8;++i){put(root.path/("selection-"+identifier(i)+".tmp"),"partial");}
    EXPECT_EQ(store->open().outcome,StoreOutcome::not_initialized);EXPECT_EQ(store->commit(0,selection()).outcome,StoreOutcome::capacity);
    EXPECT_EQ(std::distance(std::filesystem::directory_iterator(root.path),std::filesystem::directory_iterator{}),9);
    put(root.path/"unexpected","x");EXPECT_EQ(store->open().outcome,StoreOutcome::recovery_required);
}
TEST_F(BranchSelectionStore, RawCompareAndCancellationFencePublication) {
    ASSERT_EQ(store->commit(0,selection()).outcome,StoreOutcome::saved);auto next=selection();next.revision=2;
    faults->observe=[&](auto method,auto,bool after){if(method=="write"&&after){put(root.path/"selection.json",*encode_config_branch_selections(selection())+" ");}};
    EXPECT_EQ(store->commit(1,next).outcome,StoreOutcome::conflict);faults->observe={};
    std::stop_source stop;stop.request_stop();FileOperation op;op.stop=stop.get_token();
    EXPECT_EQ(store->commit(1,next,op).outcome,StoreOutcome::cancelled);
    EXPECT_EQ(store->open().document->selections().revision,1U);
}
TEST_F(BranchSelectionStore, FailedWriteAndCancelAfterRenameNeverReportSaved) {
    ASSERT_EQ(store->commit(0,selection()).outcome,StoreOutcome::saved);auto next=selection();next.revision=2;
    faults->fault=[](auto method,auto,bool after)->std::optional<FileError>{
        if(method=="write"&&!after){return FileError::no_space;}return {};
    };
    EXPECT_EQ(store->commit(1,next).outcome,StoreOutcome::capacity);faults->fault={};
    std::stop_source stop;FileOperation op;op.stop=stop.get_token();
    faults->observe=[&](auto method,auto,bool after){if(method=="replace"&&after){stop.request_stop();}};
    EXPECT_EQ(store->commit(1,next,op).outcome,StoreOutcome::commit_indeterminate);faults->observe={};
    const auto actual=store->open();ASSERT_TRUE(actual.document);EXPECT_EQ(actual.document->selections().revision,2U);
}
} // namespace
