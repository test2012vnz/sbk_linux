#include <sbk_edge/manager/linux/config_branch_bootstrap.hpp>
#include "support/durable_test_support.hpp"
#include <nlohmann/json.hpp>
#include <gtest/gtest.h>
#include <limits>
#include <cerrno>
#include <stop_token>
#include <grp.h>
#include <linux/capability.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

namespace {
using namespace sbk::edge;
namespace boot=manager::linux;
namespace native=platform::linux;
using Error=native::ReleaseFilesError;
using J=nlohmann::json;
class Clock final : public update::UpdateClock {
public:
    update::ClockPair value{1000,1100};
    std::optional<update::ClockPair> now() const noexcept override {return value;}
};
J context_json(){
    return {{"format","sbk.update.committed-install-context"},{"version",1},{"context_id",file_test::identifier(1)},{"revision","1"},
        {"slots",J::array({{{"slot","slot-a"},{"release_sha256",std::string(64,'a')},{"generation","0"},{"operation_id",nullptr},{"job_id",nullptr}},
            {{"slot","slot-b"},{"release_sha256",std::string(64,'b')},{"generation","12"},{"operation_id",file_test::identifier(2)},{"job_id",file_test::identifier(3)}}})}};
}
class RootContext : public ::testing::Test {
protected:
    file_test::TempRoot root;
    Clock clock;
    std::stop_source stop;
    native::ProtectedFileLocation location{root.path,"install-context.json",0};
    update::UpdateWindow window(){return {clock,{1000,1100},10000,5,stop.get_token()};}
    void write(const J& value){file_test::put(root.path/"install-context.json",value.dump(2)+'\n');}
    void SetUp() override {
        if(::geteuid()!=0){GTEST_SKIP()<<"positive Root provenance requires uid0";}
        {auto initialized=file_test::files(root.path);}
        write(context_json());
    }
};
TEST_F(RootContext, CapturesRootFileAndHoldsExclusiveLockWithoutGrantingBoot) {
    auto captured=boot::capture_root_install_context(location,window());ASSERT_EQ(captured.error,Error::none);ASSERT_TRUE(captured.context);
    EXPECT_EQ(captured.context->context_id(),file_test::identifier(1));EXPECT_EQ(captured.context->revision(),1U);
    ASSERT_EQ(captured.context->slots().size(),2U);EXPECT_EQ(captured.context->slots()[1].generation,12U);
    EXPECT_EQ(captured.context->slots()[1].job_id,file_test::identifier(3));EXPECT_EQ(captured.context->check(window()),Error::none);
    EXPECT_FALSE(native::open_existing_durable_files(root.path).ok());captured.context.reset();
    EXPECT_TRUE(native::open_existing_durable_files(root.path).ok());
}
TEST_F(RootContext, ClosedKeysTypesCounterOverflowAndGenerationContextReject) {
    const auto good=context_json();
    for(unsigned i=0;i<15;++i){auto bad=good;
        if(i==0){bad["extra"]=true;}if(i==1){bad["revision"]=1;}if(i==2){bad["revision"]="01";}
        if(i==3){bad["revision"]="18446744073709551616";}if(i==4){bad["slots"][1]["generation"]="-1";}
        if(i==5){bad["slots"][0]["job_id"]=file_test::identifier(3);}if(i==6){bad["slots"][1]["operation_id"]=nullptr;}
        if(i==7){bad["slots"].push_back(bad["slots"][0]);}if(i==8){bad["slots"][0]["release_sha256"]=std::string(64,'0');}
        if(i==9){bad["slots"][0]["slot"]="../a";}if(i==10){bad["slots"]=J::array();}if(i==11){bad["version"]=1.0;}
        if(i==12){bad["context_id"]=std::string(32,'0');}if(i==13){bad["slots"][1]["job_id"]=false;}
        if(i==14){bad["slots"][1]["operation_id"]=file_test::identifier(0);}
        SCOPED_TRACE(i);write(bad);const auto failed=boot::capture_root_install_context(location,window());
        EXPECT_EQ(failed.error,Error::invalid_document);EXPECT_FALSE(failed.context);
    }
    write(good);ASSERT_TRUE(boot::capture_root_install_context(location,window()).context);
}
TEST_F(RootContext, RejectsDuplicateBomNulOversizeAndExcessSlots) {
    const auto raw=context_json().dump();
    for(const auto& bad:std::vector<std::string>{"{\"revision\":\"1\","+raw.substr(1),"\xef\xbb\xbf"+raw,raw+std::string(1,'\0'),std::string(16385,' ')}){
        file_test::put(root.path/"install-context.json",bad);EXPECT_FALSE(boot::capture_root_install_context(location,window()).context);
    }
    auto value=context_json();for(unsigned i=0;i<7;++i){auto slot=value["slots"][0];slot["slot"]="extra-"+std::to_string(i);value["slots"].push_back(slot);}
    write(value);EXPECT_FALSE(boot::capture_root_install_context(location,window()).context);
    value=context_json();value["revision"]="18446744073709551615";value["slots"][1]["generation"]="18446744073709551615";
    write(value);const auto captured=boot::capture_root_install_context(location,window());ASSERT_TRUE(captured.context);
    EXPECT_EQ(captured.context->revision(),std::numeric_limits<std::uint64_t>::max());
}
TEST_F(RootContext, AtomicReplacementAndInPlaceMutationFencePinnedContext) {
    {
        const auto captured=boot::capture_root_install_context(location,window());ASSERT_TRUE(captured.context);
        file_test::put(root.path/"replacement",context_json().dump());std::filesystem::rename(root.path/"replacement",root.path/"install-context.json");
        EXPECT_EQ(captured.context->check(window()),Error::changed);
    }
    const auto captured=boot::capture_root_install_context(location,window());ASSERT_TRUE(captured.context);
    auto value=context_json();value["revision"]="2";write(value);EXPECT_EQ(captured.context->check(window()),Error::changed);
}
TEST_F(RootContext, MissingRootLockOrRecordAndUnsafePermissionsNeverRepair) {
    std::filesystem::remove(root.path/"owner.lock");EXPECT_FALSE(boot::capture_root_install_context(location,window()).context);
    EXPECT_FALSE(std::filesystem::exists(root.path/"owner.lock"));{auto initialized=file_test::files(root.path);}
    std::filesystem::remove(root.path/"install-context.json");EXPECT_FALSE(boot::capture_root_install_context(location,window()).context);
    EXPECT_FALSE(std::filesystem::exists(root.path/"install-context.json"));write(context_json());
    ASSERT_EQ(::chmod((root.path/"install-context.json").c_str(),0666),0);
    EXPECT_FALSE(boot::capture_root_install_context(location,window()).context);
    struct stat stat{};ASSERT_EQ(::stat((root.path/"install-context.json").c_str(),&stat),0);EXPECT_EQ(stat.st_mode&0777,0666U);
}
TEST_F(RootContext, HardlinkAndSymlinkDoNotSupplyProtectedInstallEvidence) {
    file_test::TempRoot elsewhere;
    std::filesystem::create_hard_link(root.path/"install-context.json",elsewhere.path/"linked");
    EXPECT_FALSE(boot::capture_root_install_context(location,window()).context);
    std::filesystem::remove(elsewhere.path/"linked");
    std::filesystem::rename(root.path/"install-context.json",elsewhere.path/"record");
    std::filesystem::create_symlink(elsewhere.path/"record",root.path/"install-context.json");
    EXPECT_FALSE(boot::capture_root_install_context(location,window()).context);
}
TEST_F(RootContext, CancellationDeadlineAndSuspendFenceContext) {
    const auto captured=boot::capture_root_install_context(location,window());ASSERT_TRUE(captured.context);
    clock.value.boottime_ms+=6;EXPECT_EQ(captured.context->check(window()),Error::window_closed);
    clock.value={10000,10100};EXPECT_EQ(captured.context->check(window()),Error::window_closed);
    clock.value={1000,1100};stop.request_stop();EXPECT_EQ(captured.context->check(window()),Error::window_closed);
    EXPECT_EQ(boot::capture_root_install_context(location,window()).error,Error::window_closed);
}
TEST(NativeBranchBoot, MissingActualBootAndSignatureProofCannotIssueAuthority) {
    file_test::TempRoot context,selection;Clock clock;
    const boot::ConfigBranchNativeBootPaths paths{{context.path,"install-context.json",0},{selection.path,"selection.json",0}};
    const update::UpdateWindow window{clock,{1000,1100},10000,5,{}};
    const auto failed=boot::capture_config_branch_native_boot(paths,{}, {},window);
    EXPECT_NE(failed.error,Error::none);EXPECT_FALSE(failed.authority);EXPECT_FALSE(failed.selection);
    EXPECT_FALSE(std::filesystem::exists(context.path/"owner.lock"));
}
TEST(NativeBranchBoot, CallerUidPathAndExcessWindowPolicyCannotCreateRootEvidence) {
    file_test::TempRoot root;Clock clock;update::UpdateWindow window{clock,{1000,1100},10000,5,{}};
    for(const auto& location:std::vector<native::ProtectedFileLocation>{{root.path,"install-context.json",123},{root.path,"other.json",0},{"relative","install-context.json",0}}){
        EXPECT_FALSE(boot::capture_root_install_context(location,window).context);
    }
    boot::ConfigBranchNativeBootPaths paths{{root.path,"install-context.json",0},{root.path,"selection.json",0}};
    EXPECT_FALSE(boot::capture_config_branch_native_boot(paths,{}, {},window).authority);
    file_test::TempRoot other;paths.selection.root=other.path;window.deadline_ms=31001;
    EXPECT_FALSE(boot::capture_config_branch_native_boot(paths,{}, {},window).authority);
    EXPECT_FALSE(std::filesystem::exists(root.path/"owner.lock"));
}
TEST(NativeBranchBoot, UnprivilegedProcessCannotClaimRootPublicationAuthority) {
    file_test::TempRoot root;Clock clock;const update::UpdateWindow window{clock,{1000,1100},10000,5,{}};
    const native::ProtectedFileLocation location{root.path,"install-context.json",0};
    if(::geteuid()!=0){EXPECT_EQ(boot::capture_root_install_context(location,window).error,Error::unsafe);return;}
    const auto child=::fork();ASSERT_GE(child,0);
    if(child==0){
        if(::setgroups(0,nullptr)||::setgid(65534)||::setuid(65534)){::_exit(2);}
        const auto denied=boot::capture_root_install_context(location,window);
        ::_exit(denied.error==Error::unsafe&&!denied.context?0:1);
    }
    int status=0;pid_t result;
    do{result=::waitpid(child,&status,0);}while(result<0&&errno==EINTR);
    ASSERT_EQ(result,child);ASSERT_TRUE(WIFEXITED(status));EXPECT_EQ(WEXITSTATUS(status),0);
    EXPECT_FALSE(std::filesystem::exists(root.path/"owner.lock"));
}

TEST(NativeBranchBoot, ForegroundDropsAllRootIdentitiesAndCannotRegainThem) {
    if(::getuid()||::geteuid()){
        GTEST_SKIP()<<"requires isolated UID 0 with CAP_SETUID and CAP_SETGID";
    }
    __user_cap_header_struct header{_LINUX_CAPABILITY_VERSION_3,0};
    __user_cap_data_struct parent[_LINUX_CAPABILITY_U32S_3]{};
    ASSERT_EQ(::syscall(SYS_capget,&header,parent),0);
    constexpr auto required=(1U<<CAP_SETUID)|(1U<<CAP_SETGID);
    if((parent[0].effective&required)!=required){
        GTEST_SKIP()<<"requires isolated UID 0 with CAP_SETUID and CAP_SETGID";
    }
    const auto child=::fork();
    ASSERT_GE(child,0);
    if(child==0){
        constexpr uid_t service_uid=65534;
        constexpr gid_t service_gid=65534;
        if(!boot::drop_config_branch_privileges(service_uid,service_gid)){::_exit(2);}
        __user_cap_data_struct actual[_LINUX_CAPABILITY_U32S_3]{};
        if(::getuid()!=service_uid||::geteuid()!=service_uid||::getgid()!=service_gid||::getegid()!=service_gid||
            ::getgroups(0,nullptr)!=0||::prctl(PR_GET_NO_NEW_PRIVS,0,0,0,0)!=1||::syscall(SYS_capget,&header,actual)||
            ::setuid(0)==0||::setgid(0)==0){
            ::_exit(3);
        }
        for(const auto& word:actual){
            if(word.effective||word.permitted||word.inheritable){::_exit(4);}
        }
        ::_exit(0);
    }
    int status{};
    pid_t result;
    do{result=::waitpid(child,&status,0);}while(result<0&&errno==EINTR);
    ASSERT_EQ(result,child);
    ASSERT_TRUE(WIFEXITED(status));
    EXPECT_EQ(WEXITSTATUS(status),0);
}
} // namespace
