#include <sbk_edge/storage/config_branch.hpp>
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <fstream>
#include <iterator>
#include <limits>
#include <stdexcept>

namespace {
using namespace sbk::edge::storage;
using Json = nlohmann::json;
std::string id(char value) { return std::string(32,value); }
std::string golden() {
    std::ifstream file(std::string(SBK_EDGE_SOURCE_ROOT)+"/tests/fixtures/storage/config-branch-plan-v1.json",std::ios::binary);
    if (!file) { throw std::runtime_error("missing branch golden fixture"); }
    return {std::istreambuf_iterator<char>(file),std::istreambuf_iterator<char>()};
}
ConfigBranchForkPlan plan() {
    return {id('c'),id('b'),"manager.config","single-root-to-branches-v1",std::string(64,'2'),
        id('5'),{id('1'),"local",id('2'),7,id('3')},std::string(64,'a'),2,std::nullopt,
        id('6'),id('7'),id('8'),{{"local",7,id('3'),id('9'),std::string(64,'d'),std::string(64,'e')},
        {"secondary",2,id('4'),id('a'),std::string(64,'d'),std::string(64,'f')}}};
}
void rejected(const ConfigBranchForkPlan& value) {
    EXPECT_FALSE(valid_config_branch_plan(value));
    EXPECT_FALSE(encode_config_branch_plan(value));
    EXPECT_FALSE(config_branch_target_version(value,"local"));
}

TEST(ConfigBranchTest, GoldenRoundTripAndFreshNamespace) {
    const auto value=plan();
    ASSERT_TRUE(valid_config_branch_plan(value));
    ASSERT_EQ(encode_config_branch_plan(value),golden());
    const auto decoded=decode_config_branch_plan(golden());
    ASSERT_TRUE(decoded); EXPECT_EQ(*decoded,value);
    const auto target=config_branch_target_version(*decoded,"local");
    ASSERT_TRUE(target);
    EXPECT_EQ(*target,(ConfigVersion{id('7'),"local",id('8'),1,id('9')}));
    EXPECT_NE(*target,value.expected_source);
    EXPECT_FALSE(config_branch_target_version(*decoded,"unknown"));
}
TEST(ConfigBranchTest, OrderNeverDeterminesBindingIdentity) {
    auto value=plan(); std::reverse(value.bindings.begin(),value.bindings.end());
    EXPECT_EQ(encode_config_branch_plan(value),golden());
    const auto target=config_branch_target_version(value,"secondary");
    ASSERT_TRUE(target); EXPECT_EQ(target->generation_id,id('a')); EXPECT_EQ(target->revision,1U);
}
TEST(ConfigBranchTest, ReusedSourceNamespacesAreRejected) {
    auto value=plan(); value.target_branch_id=value.source_branch_id; rejected(value);
    value=plan(); value.target_store_id=value.expected_source.store_id; rejected(value);
    value=plan(); value.target_config_epoch=value.expected_source.config_epoch; rejected(value);
    value=plan(); value.bindings[1].target_generation_id=value.bindings[0].source_generation_id; rejected(value);
    value=plan(); value.bindings[1].target_generation_id=value.bindings[0].target_generation_id; rejected(value);
}
TEST(ConfigBranchTest, ActiveSourceAndBindingSetMustMatch) {
    auto value=plan(); value.bindings.erase(value.bindings.begin()); rejected(value);
    value=plan(); ++value.bindings[0].source_revision; rejected(value);
    value=plan(); value.bindings[0].source_generation_id=id('f'); rejected(value);
    value=plan(); value.bindings[1].binding_id="local"; rejected(value);
    value=plan(); value.bindings.clear(); rejected(value);
}
TEST(ConfigBranchTest, BindingLimitUsesActualList) {
    auto value=plan();
    for (unsigned i=0;i<6;++i) {
        auto row=value.bindings[1]; row.binding_id="port-"+std::to_string(i);
        row.target_generation_id=std::string(31,'b')+static_cast<char>('1'+i); value.bindings.push_back(row);
    }
    EXPECT_TRUE(valid_config_branch_plan(value));
    EXPECT_TRUE(decode_config_branch_plan(*encode_config_branch_plan(value)));
    auto row=value.bindings.back(); row.binding_id="ninth"; row.target_generation_id=id('f');
    value.bindings.push_back(row); rejected(value);
}
TEST(ConfigBranchTest, SharedParentGenerationMustHaveIdenticalMetadata) {
    auto value=plan(); const auto original=value.bindings[1].target_generation_id;
    value.bindings[1]=value.bindings[0]; value.bindings[1].binding_id="secondary";
    value.bindings[1].target_generation_id=original;
    EXPECT_TRUE(valid_config_branch_plan(value));
    ++value.bindings[1].source_revision; rejected(value); --value.bindings[1].source_revision;
    value.bindings[1].hardware_sha256=std::string(64,'a'); rejected(value);
    value.bindings[1].hardware_sha256=value.bindings[0].hardware_sha256;
    value.bindings[1].content_sha256=std::string(64,'a'); rejected(value);
}
TEST(ConfigBranchTest, ResetFloorRequiresExplicitCompletedAnchor) {
    auto value=plan(); value.source_store_format=3; rejected(value);
    value.completed_reset=ConfigBranchResetAnchor{id('d'),std::string(64,'b'),1};
    ASSERT_TRUE(valid_config_branch_plan(value));
    EXPECT_EQ(decode_config_branch_plan(*encode_config_branch_plan(value)),value);
    value.source_store_format=2; rejected(value);
    value.source_store_format=3; value.completed_reset->protocol=0; rejected(value);
    value.completed_reset->protocol=1; value.completed_reset->record_sha256=std::string(64,'0'); rejected(value);
    value.completed_reset->record_sha256=std::string(64,'a'); value.completed_reset->operation_id=id('0'); rejected(value);
}
TEST(ConfigBranchTest, ParentRevisionCanExhaustItsOwnNamespace) {
    auto value=plan(); value.expected_source.revision=std::numeric_limits<std::uint64_t>::max();
    value.bindings[0].source_revision=value.expected_source.revision;
    ASSERT_TRUE(valid_config_branch_plan(value));
    EXPECT_EQ(decode_config_branch_plan(*encode_config_branch_plan(value)),value);
    EXPECT_EQ(config_branch_target_version(value,"local")->revision,1U);
}
TEST(ConfigBranchTest, TokensAndIdsMatchStoreGrammar) {
    auto value=plan(); value.bindings[1].binding_id="secondary.with-dot"; rejected(value);
    value=plan(); value.expected_source.binding_id="local.with-dot"; rejected(value);
    for (const auto bad:{"/tmp/path","../relative","A","","a b"}) {
        value=plan(); value.migration_id=bad; rejected(value);
    }
    value=plan(); value.owner_id=std::string(65,'a'); rejected(value);
    value=plan(); value.job_id=id('A'); rejected(value);
    value=plan(); value.operation_id=id('0'); rejected(value);
    value=plan(); value.target_release_sha256=std::string(63,'a'); rejected(value);
    value=plan(); value.migration_id="unknown-but-valid";
    EXPECT_TRUE(valid_config_branch_plan(value)); // Lookup/admission belongs to the owner.
}
TEST(ConfigBranchTest, RevisionEncodingRejectsCoercionAndOverflow) {
    const Json good=Json::parse(golden());
    for (const Json& bad:{Json(true),Json(7),Json("0"),Json("07"),Json("+7"),Json("-1"),
             Json("18446744073709551616"),Json("7x"),Json("7 ")}) {
        auto value=good; value["source"]["expected"]["revision"]=bad;
        EXPECT_FALSE(decode_config_branch_plan(value.dump()))<<bad;
        value=good; value["bindings"][0]["source_revision"]=bad;
        EXPECT_FALSE(decode_config_branch_plan(value.dump()))<<bad;
    }
}
TEST(ConfigBranchTest, ClosedKeysAndTypesAtEveryLevel) {
    const Json good=Json::parse(golden());
    for (const auto pointer:{"","/source","/source/expected","/target","/bindings/0"}) {
        auto value=good; value[Json::json_pointer(pointer)]["unexpected"]=1;
        EXPECT_FALSE(decode_config_branch_plan(value.dump()))<<pointer;
    }
    for (const Json& bad:{Json(0),Json(2),Json(true),Json("1"),Json(1.0),Json(-1)}) {
        auto value=good; value["format_version"]=bad; EXPECT_FALSE(decode_config_branch_plan(value.dump()));
    }
    auto value=good; value["source"]["store_format"]=true; EXPECT_FALSE(decode_config_branch_plan(value.dump()));
    value=good; value.erase("job_id"); EXPECT_FALSE(decode_config_branch_plan(value.dump()));
    value=good; value["bindings"]=Json::object(); EXPECT_FALSE(decode_config_branch_plan(value.dump()));
    value=good; value["source"]["completed_reset"]=Json::object(); EXPECT_FALSE(decode_config_branch_plan(value.dump()));
}
TEST(ConfigBranchTest, DuplicateKeysCannotChangeMeaning) {
    auto raw=golden(); raw.insert(1,"\"format_version\":2,"); EXPECT_FALSE(decode_config_branch_plan(raw));
    raw=golden(); const auto pos=raw.find("\"store_id\":"); ASSERT_NE(pos,raw.npos);
    raw.insert(pos,"\"store_id\":\""+id('f')+"\","); EXPECT_FALSE(decode_config_branch_plan(raw));
    raw=golden(); raw.insert(1,"\"format_\\u0076ersion\":1,"); EXPECT_FALSE(decode_config_branch_plan(raw));
}
TEST(ConfigBranchTest, InputIsBoundedAndTextEncodingIsStrict) {
    EXPECT_FALSE(decode_config_branch_plan(""));
    EXPECT_FALSE(decode_config_branch_plan(std::string(config_branch_plan_max_bytes+1,' ')));
    EXPECT_FALSE(decode_config_branch_plan(std::string(80,'[')+"0"+std::string(80,']')));
    auto raw=golden(); raw.push_back('\0'); EXPECT_FALSE(decode_config_branch_plan(raw));
    raw=golden(); raw.push_back('x'); EXPECT_FALSE(decode_config_branch_plan(raw));
    EXPECT_FALSE(decode_config_branch_plan(std::string("\xef\xbb\xbf")+golden()));
    raw=golden(); raw[raw.find("manager")]=static_cast<char>(0xff); EXPECT_FALSE(decode_config_branch_plan(raw));
    raw=golden(); raw.insert(1,"\"extra\":"+std::string(10,'[')+"0"+std::string(10,']')+",");
    EXPECT_FALSE(decode_config_branch_plan(raw));
    raw=golden(); raw.append(config_branch_plan_max_bytes-raw.size(),' ');
    EXPECT_TRUE(decode_config_branch_plan(raw)); // The cap is inclusive.
}
} // namespace
