#include "rauc_journal_readers.hpp"
#include <gtest/gtest.h>
#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace sbk::edge::root_journal_readers;
using Bytes = std::vector<unsigned char>;
Json declaration() { return Json::parse(support_text); }
Support current() { return parse(support_text).value(); }
std::array<std::optional<Support>,3> readers() { return {current(),current(),current()}; }
std::vector<Observed> absent() {
    std::vector<Observed> result; for (auto id : formats) { result.push_back({std::string(id),{}}); } return result;
}
void put(Bytes& out, std::size_t at, std::uint64_t value, unsigned width) {
    for (unsigned i=0;i<width;++i) { out.at(at+i)=static_cast<unsigned char>(value>>(8U*i)); }
}
Bytes note(std::string_view body=support_text, std::string_view name=std::string_view("SBKEDGE\0",8), std::uint32_t type=note_type) {
    const auto name_size=(name.size()+3U)&~std::size_t{3}, body_size=(body.size()+3U)&~std::size_t{3};
    Bytes out(12+name_size+body_size); put(out,0,name.size(),4); put(out,4,body.size(),4); put(out,8,type,4);
    std::copy(name.begin(),name.end(),out.begin()+12); std::copy(body.begin(),body.end(),out.begin()+static_cast<std::ptrdiff_t>(12+name_size)); return out;
}
Bytes elf(Bytes segment=note(), unsigned machine=183) {
    Bytes out(120+segment.size()); out[0]=0x7f; out[1]='E'; out[2]='L'; out[3]='F'; out[4]=2; out[5]=1; out[6]=1;
    put(out,16,3,2); put(out,18,machine,2); put(out,20,1,4); put(out,32,64,8); put(out,52,64,2); put(out,54,56,2); put(out,56,1,2);
    put(out,64,4,4); put(out,72,120,8); put(out,96,segment.size(),8); std::copy(segment.begin(),segment.end(),out.begin()+120); return out;
}

TEST(RootReaderDeclaration, CurrentAndReorderedDeclarationsUseStableFormatIds) {
    const auto value=current(); EXPECT_EQ(value.values[1].read,(Range{2,5})); EXPECT_EQ(value.values[3].write,(Range{1,2}));
    auto shuffled=declaration(); std::reverse(shuffled["formats"].begin(),shuffled["formats"].end());
    const auto parsed=parse(shuffled.dump()); ASSERT_TRUE(parsed);
    for (std::size_t i=0;i<formats.size();++i) { EXPECT_EQ(parsed->values[i].read,value.values[i].read); EXPECT_EQ(parsed->values[i].write,value.values[i].write); }
}
TEST(RootReaderDeclaration, ActualWritersCannotBeDisabledOrUnderstated) {
    EXPECT_TRUE(permits_writes(current(),native_health_writes));
    EXPECT_TRUE(permits_writes(current(),activation_writes));
    for (const auto& required:native_health_writes) {
        auto value=current(); value.values[static_cast<std::size_t>(required.format)].write.reset();
        EXPECT_FALSE(permits_writes(value,native_health_writes));
    }
    auto value=current(); value.values[3].read={1,1}; value.values[3].write=Range{1,1};
    EXPECT_FALSE(permits_writes(value,native_health_writes));
    EXPECT_TRUE(permits_writes(value,activation_writes));
    const std::array<WriteRequirement,1> invalid{{{static_cast<FormatId>(99),{1,1}}}};
    EXPECT_FALSE(permits_writes(current(),invalid));
}
TEST(RootReaderDeclaration, DisabledWriterIsExplicitAndAllReadsRemainRequired) {
    auto value=declaration(); for (auto& item:value["formats"]) { item["write"]=nullptr; }
    const auto parsed=parse(value.dump()); ASSERT_TRUE(parsed); EXPECT_FALSE(parsed->values[0].write);
    value["formats"][0].erase("write"); EXPECT_FALSE(parse(value.dump()));
}
TEST(RootReaderDeclaration, MissingExtraDuplicateAndUnknownFormatsAreRejected) {
    auto value=declaration(); value["formats"].erase(0); EXPECT_FALSE(parse(value.dump()));
    value=declaration(); value["formats"].push_back(value["formats"][0]); EXPECT_FALSE(parse(value.dump()));
    value=declaration(); value["formats"][5]=value["formats"][0]; EXPECT_FALSE(parse(value.dump()));
    value=declaration(); value["formats"][0]["id"]="future"; EXPECT_FALSE(parse(value.dump()));
}
TEST(RootReaderDeclaration, VersionFamilyTypesAndClosedFieldsAreEnforced) {
    for (const auto& invalid: {Json(true),Json(0),Json(2),Json(1.0),Json("1"),Json(nullptr)}) {
        auto value=declaration(); value["version"]=invalid; EXPECT_FALSE(parse(value.dump()));
    }
    auto value=declaration(); value["family"]="other"; EXPECT_FALSE(parse(value.dump()));
    value=declaration(); value["format"]="other"; EXPECT_FALSE(parse(value.dump()));
    value=declaration(); value["optional"]=true; EXPECT_FALSE(parse(value.dump()));
    value=declaration(); value["formats"][0]["read"]["extra"]=true; EXPECT_FALSE(parse(value.dump()));
    value=declaration(); value["formats"][0]["extra"]=true; EXPECT_FALSE(parse(value.dump()));
    EXPECT_FALSE(parse("[]")); EXPECT_FALSE(parse("null"));
}
TEST(RootReaderDeclaration, RangeBoundsIntegerTypesAndOwnWriterAreValidated) {
    for (const auto& invalid:{Json(-1),Json(0),Json(65536),Json(true),Json(1.0),Json("1"),Json(nullptr)}) {
        auto value=declaration(); value["formats"][0]["read"]["min"]=invalid; EXPECT_FALSE(parse(value.dump()));
    }
    auto value=declaration(); value["formats"][1]["read"]={{"min",4},{"max",2}}; EXPECT_FALSE(parse(value.dump()));
    value=declaration(); value["formats"][0]["write"]["max"]=2; EXPECT_FALSE(parse(value.dump()));
    value=declaration(); value["formats"][1]["write"]={{"min",3},{"max",3}}; EXPECT_TRUE(parse(value.dump()));
}
TEST(RootReaderDeclaration, DuplicateKeysEvenWhenEscapedAndTrailingDataFailClosed) {
    const std::string raw=support_text;
    EXPECT_FALSE(parse("{\"version\":1,"+raw.substr(1)));
    EXPECT_FALSE(parse("{\"vers\\u0069on\":1,"+raw.substr(1)));
    const auto at=raw.find("\"min\":1"); ASSERT_NE(at,raw.npos);
    auto nested=raw; nested.insert(at,"\"min\":1,"); EXPECT_FALSE(parse(nested));
    EXPECT_FALSE(parse(raw+"{}")); EXPECT_FALSE(parse(raw+std::string("\0ignored",8)));
    EXPECT_FALSE(parse(std::string("\xef\xbb\xbf")+raw));
}
TEST(RootReaderDeclaration, TruncationExcessiveBytesAndDepthAreRejected) {
    EXPECT_FALSE(parse("")); EXPECT_FALSE(parse(std::string(support_text).substr(0,100)));
    EXPECT_FALSE(parse(std::string(max_declaration_bytes+1,' ')));
    EXPECT_FALSE(parse("{\"nested\":[[[[[[1]]]]]]}"));
}
TEST(RootReaderAssessment, CompleteThreeSideReadersAcceptAbsentAndPresentInventory) {
    auto facts=absent(); EXPECT_EQ(assess(readers(),facts).decision,Decision::compatible);
    facts[1].present=Range{2,4}; facts[3].present=Range{1,2}; std::reverse(facts.begin(),facts.end());
    EXPECT_EQ(assess(readers(),facts).decision,Decision::compatible);
}
TEST(RootReaderAssessment, EverySideMustReadStoredDataEvenWhenAllWritesAreDisabled) {
    for (std::size_t side=0;side<3;++side) {
        auto values=readers(); for (auto& v:values) { for(auto& f:v->values) { f.write.reset(); } }
        values[side]->values[3].read={1,1}; auto facts=absent(); facts[3].present=Range{1,2};
        const auto result=assess(values,facts); EXPECT_EQ(result.decision,Decision::incompatible);
        ASSERT_EQ(result.issues.size(),1U); EXPECT_EQ(result.issues[0].reason,Reason::stored_version); EXPECT_EQ(result.issues[0].side,side);
    }
}
TEST(RootReaderAssessment, KnownAbsenceDoesNotHideFutureWritesFromAnySide) {
    for (std::size_t writer=0;writer<3;++writer) { for (std::size_t old=0;old<3;++old) {
        if (old==writer) { continue; }
        auto values=readers(); for (auto& v:values) { for(auto& f:v->values) { f.write.reset(); } }
        values[writer]->values[3].write=Range{1,2}; values[old]->values[3].read={1,1};
        const auto result=assess(values,absent()); EXPECT_EQ(result.decision,Decision::incompatible);
        ASSERT_EQ(result.issues.size(),1U); EXPECT_EQ(result.issues[0].side,old); EXPECT_EQ(result.issues[0].reason,Reason::writer_floor);
    } }
}
TEST(RootReaderAssessment, BothWriterRangeEndpointsMatter) {
    auto values=readers(); for (auto& v:values) { for(auto& f:v->values) { f.write.reset(); } }
    values[0]->values[1].write=Range{2,4}; values[2]->values[1].read={3,4};
    EXPECT_EQ(assess(values,absent()).decision,Decision::incompatible);
    values[2]->values[1].read={2,3}; EXPECT_EQ(assess(values,absent()).decision,Decision::incompatible);
}
TEST(RootReaderAssessment, UnknownSideCannotBeOmittedAndKnownConflictRemainsIncompatible) {
    for (std::size_t side=0;side<3;++side) { auto values=readers(); values[side].reset(); EXPECT_EQ(assess(values,absent()).decision,Decision::unknown); }
    auto values=readers(); values[2].reset(); auto facts=absent(); facts[1].present=Range{6,6};
    EXPECT_EQ(assess(values,facts).decision,Decision::incompatible);
}
TEST(RootReaderAssessment, InventoryMustBeCompleteUniqueKnownAndValid) {
    auto facts=absent(); facts.pop_back(); EXPECT_EQ(assess(readers(),facts).decision,Decision::unknown);
    facts=absent(); facts.push_back(facts[0]); EXPECT_EQ(assess(readers(),facts).decision,Decision::unknown);
    facts=absent(); facts[5]=facts[0]; EXPECT_EQ(assess(readers(),facts).decision,Decision::unknown);
    facts=absent(); facts[0].id="unknown"; EXPECT_EQ(assess(readers(),facts).decision,Decision::unknown);
    facts=absent(); facts[0].present=Range{2,1}; EXPECT_EQ(assess(readers(),facts).decision,Decision::unknown);
}
TEST(RootReaderAssessment, InvalidManuallyConstructedSupportNeverBypassesValidation) {
    auto values=readers(); values[0]->values[0].read={0,1}; EXPECT_EQ(assess(values,absent()).decision,Decision::unknown);
    values=readers(); values[2]->values[0].write=Range{1,2}; EXPECT_EQ(assess(values,absent()).decision,Decision::unknown);
}
TEST(RootReaderAssessment, DiagnosticsHaveABoundWithoutLosingIncompatibility) {
    auto facts=absent(); for (auto& fact:facts) { fact.present=Range{65535,65535}; }
    const auto result=assess(readers(),facts); EXPECT_EQ(result.decision,Decision::incompatible); EXPECT_EQ(result.issues.size(),16U);
}
TEST(RootReaderElf, ArmAndNativeExecutableNotesNeedNoSectionTableAndDoNotMutateInput) {
    for (unsigned machine:{62U,183U}) { auto bytes=elf(note(),machine); const auto before=bytes;
        const auto result=elf_note(bytes); ASSERT_TRUE(result); EXPECT_EQ(*result,support_text); EXPECT_EQ(bytes,before); }
    auto bytes=elf(); put(bytes,16,2,2); EXPECT_TRUE(elf_note(bytes));
}
TEST(RootReaderElf, MissingOrWrongOwnerOrTypeIsUnknown) {
    EXPECT_FALSE(elf_note(elf(note(support_text,"OTHER",note_type))));
    EXPECT_FALSE(elf_note(elf(note(support_text,std::string_view("SBKEDGE\0",8),note_type+1))));
    EXPECT_FALSE(elf_note(elf(note(support_text,"SBKEDGE",note_type))));
    auto bytes=elf(); put(bytes,64,1,4); EXPECT_FALSE(elf_note(bytes));
}
TEST(RootReaderElf, DuplicateNotesInOneSegmentAndAcrossProgramHeadersFailClosed) {
    auto segment=note(); const auto second=note(); segment.insert(segment.end(),second.begin(),second.end()); EXPECT_FALSE(elf_note(elf(segment)));
    auto bytes=elf(); bytes.insert(bytes.begin()+120,56,0); put(bytes,56,2,2); put(bytes,72,176,8);
    std::copy_n(bytes.begin()+64,56,bytes.begin()+120); EXPECT_FALSE(elf_note(bytes));
}
TEST(RootReaderElf, UnknownNotesAndFourBytePaddingDoNotHideTheDeclaration) {
    auto segment=note("123","GNU",3), target=note(); segment.insert(segment.end(),target.begin(),target.end());
    EXPECT_EQ(elf_note(elf(segment)),std::optional<std::string>(support_text));
}
TEST(RootReaderElf, TruncationAtEveryByteIsRejected) {
    auto bytes=elf(); for (std::size_t end=0;end<bytes.size();++end) { EXPECT_FALSE(elf_note(std::span<const unsigned char>(bytes).first(end)))<<end; }
}
TEST(RootReaderElf, UnsupportedClassByteOrderTypeMachineAndVersionsAreRejected) {
    for (const auto& [offset,value]:std::array<std::pair<std::size_t,unsigned char>,9>{{{0,0},{4,1},{5,2},{6,2},{16,1},{18,243},{20,2},{52,63},{54,55}}}) {
        auto bytes=elf(); bytes[offset]=value; EXPECT_FALSE(elf_note(bytes))<<offset;
    }
}
TEST(RootReaderElf, HeaderOffsetsCountsAndArithmeticOverflowAreRejected) {
    for (auto offset:{UINT64_C(0),UINT64_C(63),UINT64_C(65),std::numeric_limits<std::uint64_t>::max()}) {
        auto bytes=elf(); put(bytes,32,offset,8); EXPECT_FALSE(elf_note(bytes));
    }
    for (unsigned count:{0U,129U,65535U}) { auto bytes=elf(); put(bytes,56,count,2); EXPECT_FALSE(elf_note(bytes)); }
    auto bytes=elf(); put(bytes,72,std::numeric_limits<std::uint64_t>::max(),8); EXPECT_FALSE(elf_note(bytes));
    bytes=elf(); put(bytes,96,std::numeric_limits<std::uint64_t>::max(),8); EXPECT_FALSE(elf_note(bytes));
    bytes=elf(); put(bytes,72,121,8); EXPECT_FALSE(elf_note(bytes));
}
TEST(RootReaderElf, NoteLengthsPaddingAndMalformedSupportFailClosed) {
    for (std::size_t offset:{120U,124U}) { auto bytes=elf(); put(bytes,offset,UINT32_MAX,4); EXPECT_FALSE(elf_note(bytes)); }
    EXPECT_FALSE(elf_note(elf(note("")))); EXPECT_FALSE(elf_note(elf(note("{}"))));
    EXPECT_FALSE(elf_note(elf(note(std::string(max_declaration_bytes+1,' ')))));
    auto bytes=elf(); bytes.push_back(0); put(bytes,96,bytes.size()-120,8); EXPECT_FALSE(elf_note(bytes));
}
TEST(RootReaderElf, TotalNoteBytesAreBoundedAcrossSegments) {
    const auto target=note(); Bytes bytes(176+max_note_bytes+target.size()); const auto header=elf();
    std::copy_n(header.begin(),120,bytes.begin()); put(bytes,56,2,2); put(bytes,72,176,8); put(bytes,96,max_note_bytes,8);
    std::copy_n(bytes.begin()+64,56,bytes.begin()+120); put(bytes,128,176+max_note_bytes,8); put(bytes,152,target.size(),8);
    put(bytes,180,max_note_bytes-12,4); std::copy(target.begin(),target.end(),bytes.begin()+static_cast<std::ptrdiff_t>(176+max_note_bytes));
    EXPECT_FALSE(elf_note(bytes));
}

TEST(RootInstallReader, SeparateClosedDeclarationKeepsLegacyReadable) {
    const auto installation=parse_install(install_support_text);
    ASSERT_TRUE(installation);
    EXPECT_EQ(installation->values[0].read,(Range{1,1}));
    EXPECT_EQ(installation->values[1].write,(Range{1,1}));
    EXPECT_EQ(installation->values[2].read,(Range{1,1}));
    EXPECT_EQ(installation->values[3].write,(Range{1,1}));
    EXPECT_EQ(installation->values[5].write,(Range{1,1}));
    EXPECT_FALSE(parse(install_support_text));
    EXPECT_FALSE(parse_install(support_text));
    auto malformed=Json::parse(install_support_text);
    malformed["formats"].erase(8);
    EXPECT_FALSE(recognizes_install(malformed.dump()));
    malformed["version"]=5;
    EXPECT_TRUE(recognizes_install(malformed.dump()));
    EXPECT_FALSE(parse_install(malformed.dump()));
    malformed["formats"].erase(7);
    EXPECT_FALSE(recognizes_install(malformed.dump()));
    malformed["version"]=4;
    EXPECT_TRUE(recognizes_install(malformed.dump()));
    EXPECT_FALSE(parse_install(malformed.dump()));
    malformed["formats"].erase(6);
    EXPECT_FALSE(recognizes_install(malformed.dump()));
    malformed["version"]=3;
    EXPECT_TRUE(recognizes_install(malformed.dump()));
    EXPECT_FALSE(parse_install(malformed.dump()));
    malformed["formats"].erase(5);
    malformed["formats"].erase(4);
    EXPECT_FALSE(recognizes_install(malformed.dump()));
    malformed["version"]=2;
    EXPECT_TRUE(recognizes_install(malformed.dump()));
    EXPECT_FALSE(parse_install(malformed.dump()));
    malformed["formats"].erase(3);
    malformed["formats"].erase(2);
    EXPECT_FALSE(recognizes_install(malformed.dump()));
    malformed["version"]=1;
    EXPECT_TRUE(recognizes_install(malformed.dump()));
    EXPECT_FALSE(parse_install(malformed.dump()));
    malformed=Json::parse(install_support_text);
    malformed["formats"][1]["id"]=malformed["formats"][0]["id"];
    EXPECT_FALSE(recognizes_install(malformed.dump()));
}

TEST(RootInstallReader, WriterRequiresBothReadersAndBoundInventoryEvenWhenEmpty) {
    auto active=parse_install(install_support_text);
    auto candidate=active;
    InstallFacts facts;
    EXPECT_FALSE(permits_install_generation(active,candidate,facts));
    facts.guarded=true;
    ASSERT_TRUE(permits_install_generation(active,candidate,facts));
    EXPECT_FALSE(permits_install_generation({},candidate,facts));
    EXPECT_FALSE(permits_install_generation(active,{},facts));
    EXPECT_FALSE(permits_install_generation(active,candidate,{}));
    for (auto& format:candidate->values) { format.write.reset(); }
    EXPECT_TRUE(generation_readers_compatible(active,candidate,facts));
    EXPECT_FALSE(permits_install_generation(active,candidate,facts));
    active->values[3].write.reset();
    EXPECT_FALSE(permits_install_generation(active,candidate,facts));
    active=parse_install(install_support_text);
    candidate->values[2].read={2,2};
    EXPECT_FALSE(permits_install_generation(active,candidate,facts));
}

TEST(RootInstallReader, FallbackFormatIsRequiredBeforeAnyNewWriterEvenWhenNoObservationExists) {
    const auto current=parse_install(install_support_text);
    ASSERT_TRUE(current);
    EXPECT_EQ(current->values[8].read,(Range{1,1}));
    EXPECT_EQ(current->values[8].write,(Range{1,1}));
    InstallFacts empty; empty.guarded=true;
    auto legacy=Json::parse(install_support_text); legacy["version"]=5; legacy["formats"].erase(8);
    ASSERT_TRUE(recognizes_install(legacy.dump()));
    EXPECT_FALSE(permits_install_generation(parse_install(legacy.dump()),current,empty));
    EXPECT_FALSE(permits_install_generation(current,parse_install(legacy.dump()),empty));
    auto insufficient=current; insufficient->values[8].read={2,2}; insufficient->values[8].write.reset();
    EXPECT_FALSE(generation_readers_compatible(current,insufficient,empty));
    InstallFacts present=empty;
    for (auto& value:present.present) { value=Range{1,1}; }
    EXPECT_TRUE(generation_readers_compatible(current,current,present));
    present.present[8]=Range{2,2};
    EXPECT_FALSE(generation_readers_compatible(current,current,present));
    present.present[8]=Range{1,1}; present.present[6].reset();
    EXPECT_FALSE(generation_readers_compatible(current,current,present));
}

TEST(RootInstallReader, PreflightRequiresEveryCandidateGenerationWriterBeforeInstall) {
    const auto current=parse_install(install_support_text);
    InstallFacts facts; facts.guarded=true;
    ASSERT_TRUE(declares_generation_writer(current));
    for (std::size_t index=0;index<install_formats.size();++index) {
        auto candidate=current; candidate->values[index].write.reset();
        EXPECT_TRUE(generation_readers_compatible(current,candidate,facts));
        EXPECT_FALSE(declares_generation_writer(candidate));
        EXPECT_FALSE(permits_install_generation(current,candidate,facts));
    }
}

TEST(RootInstallReader, PendingStagingStoredAndFutureWriterVersionsAreFenced) {
    const auto active=parse_install(install_support_text);
    auto candidate=active;
    InstallFacts facts;
    facts.guarded=true;
    facts.staging=true;
    EXPECT_FALSE(permits_install_generation(active,candidate,facts));
    facts.staging=false; facts.pending=true;
    EXPECT_TRUE(generation_readers_compatible(active,candidate,facts));
    EXPECT_FALSE(permits_install_generation(active,candidate,facts));
    facts.pending=false; facts.present[1]=Range{1,1};
    EXPECT_FALSE(permits_install_generation(active,candidate,facts));
    facts.present[0]=Range{1,1}; facts.present[1].reset();
    EXPECT_FALSE(permits_install_generation(active,candidate,facts));
    facts.present[1]=Range{1,1};
    EXPECT_FALSE(permits_install_generation(active,candidate,facts));
    facts.present[2]=Range{1,1}; facts.present[3]=Range{1,1};
    EXPECT_TRUE(permits_install_generation(active,candidate,facts));
    facts.present[3]=Range{2,2};
    EXPECT_FALSE(permits_install_generation(active,candidate,facts));
    facts.present[3]=Range{1,1};
    candidate->values[3].read={1,2}; candidate->values[3].write=Range{2,2};
    EXPECT_FALSE(permits_install_generation(active,candidate,facts));
}
} // namespace
