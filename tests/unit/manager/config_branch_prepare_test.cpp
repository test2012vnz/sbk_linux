#include "manager/owner_fixture.hpp"
#include "manager/reset_fixture.hpp"
#include <sbk_edge/manager/config_branch_ipc.hpp>
#include <sbk_edge/manager/config_branch_files.hpp>
#include <sbk_edge/manager/config_branch_startup.hpp>
#include <sbk_edge/manager/linux/config_branch_broker.hpp>
#include "production_wan_boot.hpp"
#include "config_apply_state.hpp"
#include "wan_workflow.hpp"
#include <sbk_edge/update/config_branch_publication.hpp>
#include <sbk_edge/update/config_branch_activation.hpp>
#include <sbk_edge/ipc/manager_config/client.hpp>
#include <sbk_edge/ipc/manager_config/codec.hpp>
#include <sbk_edge/ipc/query.hpp>
#include <gtest/gtest.h>
#include <future>
#include <vector>
#include <openssl/evp.h>
#include <poll.h>
#include <sys/socket.h>
#include <time.h>

namespace {
using namespace owner_test;
using namespace sbk::edge::storage;
using platform::FileError;
std::string hash(std::string_view bytes) {
    std::array<unsigned char,32> output{}; unsigned count=0;
    if (EVP_Digest(bytes.data(),bytes.size(),output.data(),&count,EVP_sha256(),nullptr)!=1 || count!=output.size()) { throw std::runtime_error("fixture hash failed"); }
    constexpr char digits[]="0123456789abcdef"; std::string result(64,'0');
    for (std::size_t i=0;i<output.size();++i) { result[2*i]=digits[output[i]>>4U];result[2*i+1]=digits[output[i]&15U]; } return result;
}
// Explicit lab proof. Production must derive this interface from actual
// retained images/readers/maintenance; no permissive implementation is shipped.
class BranchPermit final : public BranchPreparationLease {
public:
    std::atomic<bool> live{true},write{true};
    std::atomic<bool> hold_allowed{},release_allowed{};
    bool valid() const noexcept override { return live.load(); }
    bool registry_write_allowed() const noexcept override { return write.load(); }
    bool permits(const ConfigBranchForkPlan& plan) const noexcept override { return live.load()&&write.load()&&plan.operation_id==operation_; }
    bool source_maintenance_allowed(const ConfigBranchForkPlan& plan) const noexcept override { return hold_allowed.load()&&permits(plan); }
    bool source_release_allowed(const ConfigBranchForkPlan& plan) const noexcept override { return release_allowed.load()&&permits(plan); }
private:
    const std::string operation_=file_test::identifier(30);
};
class TestBranchFiles final : public BranchFilesFactory {
public:
    explicit TestBranchFiles(const std::filesystem::path& root):inner_(make_config_branch_directory_factory(file_test::files(root))) {}
    std::shared_ptr<file_test::FaultControl> faults=std::make_shared<file_test::FaultControl>();
    std::atomic<unsigned> creates{},existing{};
    BranchFilesOpen open(std::string_view id,BranchFilesMode mode) override {
        if(mode==BranchFilesMode::create) {++creates;} else {++existing;}
        auto opened=inner_->open(id,mode);
        return {opened.error,opened.files?std::make_unique<file_test::FaultFiles>(std::move(opened.files),faults):nullptr};
    }
private:
    std::shared_ptr<BranchFilesFactory> inner_;
};
class BranchOwner : public ::testing::Test {
protected:
    Harness h;
    file_test::TempRoot registry_root,branches_root;
    std::shared_ptr<BranchPermit> permit=std::make_shared<BranchPermit>();
    std::shared_ptr<TestBranchFiles> factory=std::make_shared<TestBranchFiles>(branches_root.path);
    std::shared_ptr<file_test::FaultControl> journal_faults=std::make_shared<file_test::FaultControl>();
    ConfigBranchRegistryState bootstrap;
    ConfigBranchForkPlan plan;
    std::size_t branch_retained_generations{file_config_max_generations};
    void configure() {
        StoreLimits limits; limits.retained_generations=branch_retained_generations;
        h.branches=std::make_shared<ConfigBranchPrepare>(
            std::make_unique<ConfigBranchRegistry>(std::make_unique<file_test::FaultFiles>(file_test::files(registry_root.path),journal_faults)),
            factory,bootstrap,limits);
    }
    void SetUp() override {
        h.ready(); const auto version=h.version();
        auto read=h.request(OwnerAction::inspect_storage,29); read.storage_inventory=true;
        const auto captured=h.call(read); if (!captured.catalog || !captured.catalog->inventory) { throw std::runtime_error("owner scan failed"); }
        const auto& metadata=captured.catalog->metadata;
        plan={file_test::identifier(30),file_test::identifier(31),"manager.config","single-root-to-branches-v1",std::string(64,'b'),
            file_test::identifier(400),version,captured.catalog->inventory->inventory_sha256,metadata.store_metadata_format,{},
            file_test::identifier(401),file_test::identifier(402),file_test::identifier(403),
            {{"local",version.revision,version.generation_id,file_test::identifier(410),metadata.hardware_profile_digest,metadata.content_digest}}};
        bootstrap={file_test::identifier(500),file_test::identifier(501),plan.source_branch_id,version,1,{}, {}};
        h.stop(); configure(); h.authority->branch_lease=permit; h.start();
    }
    void TearDown() override { h.stop(); h.branches.reset(); }
    Submission submit(OwnerAction action=OwnerAction::prepare_branch) {
        auto request=h.request(action,30); request.expected=&plan.expected_source; request.branch_plan=&plan;
        return h.owner->submit(request);
    }
    OwnerResult prepare() { return h.wait(submit()); }
    OwnerResult recover() { return h.wait(submit(OwnerAction::recover_branch)); }
    Submission hold(std::uint64_t revision=1) {
        auto request=h.request(OwnerAction::hold_branch_source,30);request.expected=&plan.expected_source;request.branch_plan=&plan;
        request.branch_registry_revision=revision;return h.owner->submit(request);
    }
    OwnerResult release(unsigned operation=32) {
        const auto current=h.version();auto request=h.request(OwnerAction::release_branch_source,operation);
        request.expected=&current;request.branch_plan=&plan;return h.call(request);
    }
    OwnerResult maintenance() {return h.call(h.request(OwnerAction::query_branch_maintenance,30));}
    void orphan_complete_target() {
        unsigned syncs=0; bool injected=false;
        journal_faults->fault=[&](auto method,auto,bool after)->std::optional<FileError> {
            if (!injected&&method=="write"&&!after&&++syncs==3) { injected=true;return FileError::io; } return {};
        };
        const auto failed=prepare();
        if (!injected || failed.outcome==OwnerOutcome::saved) { throw std::runtime_error("receipt fault did not trigger"); }
        journal_faults->fault={}; restart();
    }
    OwnerResult query(AuthContext who=admin()) { return h.call(h.request(OwnerAction::query_branch,30,who)); }
    void restart() { h.stop(); h.branches.reset(); configure(); h.start(); }
};
TEST(ProductionCowWan, RootPipeCanOnlyRevoke) {
    if (::geteuid() != 0) { GTEST_SKIP() << "the inherited pipe must be owned by Root"; }
    int descriptors[2]{};
    ASSERT_EQ(::pipe2(descriptors, O_CLOEXEC | O_NONBLOCK), 0);
    ASSERT_FALSE(production_wan::revocation_descriptor(descriptors[1]));
    auto lease = production_wan::revocation_descriptor(descriptors[0]);
    ASSERT_TRUE(lease);
    EXPECT_TRUE(production_wan::root_present(*lease));
    EXPECT_NE(::fcntl(descriptors[0], F_GETFD) & FD_CLOEXEC, 0);
    EXPECT_EQ(::close(descriptors[1]), 0);
    EXPECT_FALSE(production_wan::root_present(*lease));
}
TEST(ProductionCowWan, RequiresActiveWriterAndRetainedFallbackReaderForNetworkSchemaTwo) {
    update::ReleaseManifest manifest;
    EXPECT_FALSE(production_wan::supports_wan_schema2(manifest, false));
    manifest.storage_support.emplace();
    auto& owners = manifest.storage_support->owners;
    owners.push_back({"manager.site", "manager", {{"sbk.config.network", {1, 1}, {1, 1}}}});
    EXPECT_FALSE(production_wan::supports_wan_schema2(manifest, false));
    auto& network = owners.front().formats.front();
    network.read.maximum = 2;
    EXPECT_TRUE(production_wan::supports_wan_schema2(manifest, false));
    EXPECT_FALSE(production_wan::supports_wan_schema2(manifest, true));
    network.write.maximum = 2;
    EXPECT_TRUE(production_wan::supports_wan_schema2(manifest, true));
    owners.front().component = "connector";
    EXPECT_FALSE(production_wan::supports_wan_schema2(manifest, false));
}
TEST_F(BranchOwner, WanV2RequiresMatchingCowAdmissionAndRechecksItBeforeBindingRename) {
    h.stop();
    h.allow_network_v2_lab = true;
    h.authority->network_v2_compatible.store(true);
    h.network = Json::parse(file_test::get(std::filesystem::path(SBK_EDGE_SOURCE_ROOT) /
        "tests/fixtures/config/site/network-v2-2eth.json"));
    const auto before = plan.expected_source;
    const auto binding_path = h.root / "bindings/local.json";
    const auto binding = file_test::get(binding_path);
    const auto name = h.site.at("display_name").get<std::string>();
    h.start();
    EXPECT_EQ(h.wait(h.save_async(name, before, 720)).outcome, OwnerOutcome::unavailable);
    h.stop();

    h.cow_wan_write = CowWanWriteAdmission{plan.target_branch_id, before.store_id, before.binding_id,
        before.config_epoch, permit};
    h.start();
    EXPECT_EQ(h.wait(h.save_async(name, before, 721)).outcome, OwnerOutcome::unavailable);
    h.stop();
    h.cow_wan_write->branch_id = plan.source_branch_id;
    h.cow_wan_write->config_epoch = file_test::identifier(900);
    h.start();
    EXPECT_EQ(h.wait(h.save_async(name, before, 722)).outcome, OwnerOutcome::unavailable);
    h.stop();
    h.cow_wan_write->config_epoch = before.config_epoch;
    h.start();

    std::atomic<bool> revoked{};
    h.faults->observe = [&](std::string_view method, std::string_view path, bool after) {
        if (method == "write" && path.starts_with("bindings/local.json.") && after) {
            permit->live.store(false);
            revoked.store(true);
        }
    };
    EXPECT_EQ(h.wait(h.save_async(name, before, 723)).outcome, OwnerOutcome::cancelled);
    h.faults->observe = {};
    EXPECT_TRUE(revoked.load());
    EXPECT_EQ(h.version(), before);
    EXPECT_EQ(file_test::get(binding_path), binding);
    EXPECT_EQ(h.call(h.request(OwnerAction::query_operation, 723)).outcome, OwnerOutcome::not_committed);
    EXPECT_EQ(factory->creates.load(), 0U);
    permit->live.store(true);
    const auto saved = h.wait(h.save_async(name, before, 724));
    ASSERT_EQ(saved.outcome, OwnerOutcome::saved);
    ASSERT_TRUE(saved.version);
    EXPECT_EQ(saved.version->revision, before.revision + 1);
}
TEST_F(BranchOwner, PrepareUsesWorkerAndRestartQueryVerifiesActualFiles) {
    const auto before=h.version(); const auto result=prepare(); ASSERT_EQ(result.outcome,OwnerOutcome::saved);
    ASSERT_TRUE(result.branch); ASSERT_TRUE(result.branch->prepared); EXPECT_TRUE(result.branch_verified); EXPECT_TRUE(result.branch_eligible);
    EXPECT_EQ(h.version(),before); EXPECT_EQ(factory->creates.load(),1U);
    const auto held=result.branch; restart(); const auto replay=query();
    EXPECT_EQ(replay.outcome,OwnerOutcome::loaded); EXPECT_TRUE(replay.branch_verified); EXPECT_TRUE(replay.branch_eligible);
    EXPECT_EQ(factory->creates.load(),1U); EXPECT_EQ(held->plan.operation_id,plan.operation_id); EXPECT_EQ(h.version(),before);
}
TEST_F(BranchOwner, OrdinaryAuthorizationAndRevokedReaderProofCannotPrepare) {
    permit->write.store(false); EXPECT_EQ(submit().outcome,OwnerOutcome::denied);
    EXPECT_FALSE(std::filesystem::exists(registry_root.path/"registry.json")); EXPECT_EQ(factory->creates.load(),0U);
    permit->write.store(true); permit->live.store(false); EXPECT_EQ(submit().outcome,OwnerOutcome::denied);
    EXPECT_FALSE(std::filesystem::exists(registry_root.path/"registry.json"));
}
TEST_F(BranchOwner, SourceMaintenanceIsExplicitDefaultDenyAndPreservesReadonlySnapshot) {
    EXPECT_EQ(hold().outcome,OwnerOutcome::denied);EXPECT_FALSE(std::filesystem::exists(registry_root.path/"registry.json"));
    permit->hold_allowed.store(true);const auto before=h.version();
    const auto held=h.wait(hold());ASSERT_EQ(held.outcome,OwnerOutcome::saved);ASSERT_TRUE(held.branch_maintenance);
    EXPECT_EQ(held.branch_registry_revision,2U);EXPECT_EQ(h.status().readiness,ConfigReadiness::maintenance);
    EXPECT_TRUE(h.status().source_maintenance);EXPECT_EQ(h.version(),before);
    EXPECT_EQ(h.status().held_source_plan_sha256,held.branch_maintenance->plan_sha256);
    {auto read=h.view();ASSERT_TRUE(read.lease);EXPECT_TRUE(read.lease.view().authoritative());}
    auto inspect=h.request(OwnerAction::inspect_storage,609);inspect.storage_inventory=true;
    const auto catalog=h.call(inspect);ASSERT_TRUE(catalog.catalog);EXPECT_TRUE(catalog.catalog->inventory);
    EXPECT_EQ(h.wait(h.save_async("denied",before,601)).outcome,OwnerOutcome::busy);
    EXPECT_EQ(h.apply_start().outcome,OwnerOutcome::busy);
    EXPECT_EQ(h.wait(hold()).outcome,OwnerOutcome::loaded);
    EXPECT_EQ(prepare().outcome,OwnerOutcome::saved);
    EXPECT_TRUE(query().branch_verified);EXPECT_EQ(h.version(),before);
    restart();EXPECT_TRUE(h.status().source_maintenance);
    EXPECT_EQ(h.status().held_source_plan_sha256,held.branch_maintenance->plan_sha256);
    EXPECT_EQ(h.wait(h.save_async("still denied",before,602)).outcome,OwnerOutcome::busy);
    const auto inspected=maintenance();ASSERT_TRUE(inspected.branch_maintenance);EXPECT_FALSE(inspected.branch_maintenance->release);
}
TEST_F(BranchOwner, ExplicitReleaseIsBoundedIdempotentAndSurvivesRestart) {
    permit->hold_allowed.store(true);ASSERT_EQ(h.wait(hold()).outcome,OwnerOutcome::saved);
    const auto current=h.version();auto request=h.request(OwnerAction::release_branch_source,32);request.expected=&current;request.branch_plan=&plan;
    EXPECT_EQ(h.owner->submit(request).outcome,OwnerOutcome::denied);
    permit->release_allowed.store(true);const auto done=release();ASSERT_EQ(done.outcome,OwnerOutcome::saved);
    ASSERT_TRUE(done.branch_maintenance);ASSERT_TRUE(done.branch_maintenance->release);
    EXPECT_EQ(release().outcome,OwnerOutcome::loaded);EXPECT_EQ(release(33).outcome,OwnerOutcome::conflict);
    EXPECT_FALSE(h.status().source_maintenance);EXPECT_EQ(h.status().readiness,ConfigReadiness::ready);
    EXPECT_TRUE(h.status().held_source_plan_sha256.empty());
    restart();EXPECT_FALSE(h.status().source_maintenance);EXPECT_TRUE(h.status().held_source_plan_sha256.empty());
    EXPECT_EQ(h.wait(hold()).outcome,OwnerOutcome::conflict);
    EXPECT_EQ(h.wait(h.save_async("after release",current,603)).outcome,OwnerOutcome::saved);
}
TEST_F(BranchOwner, SourceHoldCannotInterruptAnInflightApply) {
    h.sessions();ASSERT_EQ(h.apply_start().outcome,OwnerOutcome::accepted);permit->hold_allowed.store(true);
    EXPECT_EQ(h.wait(hold()).outcome,OwnerOutcome::busy);EXPECT_FALSE(h.status().source_maintenance);
    EXPECT_FALSE(std::filesystem::exists(registry_root.path/"registry.json"));
}
TEST_F(BranchOwner, FactoryResetCannotPreemptSourceHold) {
    h.stop();auto environment=std::make_shared<reset_test::LabResetEnvironment>(h);h.reset_environment=environment;h.start();
    permit->hold_allowed.store(true);ASSERT_EQ(h.wait(hold()).outcome,OwnerOutcome::saved);
    const auto before=h.version();EXPECT_EQ(h.owner->factory_reset(reset_test::request(before,60)).outcome,OwnerOutcome::busy);
    EXPECT_EQ(environment->safety->purges.load(),0U);EXPECT_EQ(h.version(),before);
}
// The kernel authenticates this test process. Only the fixture endorses
// frames without a signed boot, which the real Root issuer still requires.
class WriterPeer {
public:
    WriterPeer() {
        if(::socketpair(AF_UNIX,SOCK_SEQPACKET|SOCK_CLOEXEC,0,ends_.data())!=0){
            throw std::runtime_error("branch writer socketpair");
        }
        const int enabled=1;
        for(const auto fd:ends_){
            if(::setsockopt(fd,SOL_SOCKET,SO_PASSCRED,&enabled,sizeof(enabled))!=0){
                close(ends_[0]);
                close(ends_[1]);
                throw std::runtime_error("branch writer credentials");
            }
        }
    }
    ~WriterPeer(){close(ends_[0]);close(ends_[1]);}
    WriterPeer(const WriterPeer&)=delete;
    WriterPeer& operator=(const WriterPeer&)=delete;
    update::RootJobBrokerResult negotiate(update::RootBranchWriteScope scope,bool obsolete_frame=false,
                                          std::string_view lifetime="0fa0") {
        auto root=std::async(std::launch::async,[&]{
            pollfd input{ends_[0],POLLIN,0};
            if(::poll(&input,1,1000)!=1){return false;}
            std::array<char,104> frame{};
            if(::recv(ends_[0],frame.data(),frame.size(),MSG_DONTWAIT)!=static_cast<ssize_t>(frame.size())){return false;}
            std::string reply(frame.begin(),frame.end());
            if(!reply.starts_with("SBKJOB2?")){return false;}
            expected_attachment_=reply;
            expected_attachment_[7]='.';
            reply[6]=obsolete_frame?'1':'2';
            reply[7]='!';
            reply+=lifetime;
            return ::send(ends_[0],reply.data(),reply.size(),MSG_NOSIGNAL)==static_cast<ssize_t>(reply.size());
        });
        auto lease=update::request_root_branch_write_lease(ends_[1],{::getpid(),0,0},std::move(scope),Clock::now()+4s);
        if(!root.get()){throw std::runtime_error("branch writer test frame");}
        return lease;
    }
    bool acknowledged(){
        pollfd input{ends_[0],POLLIN,0};
        if(::poll(&input,1,1000)!=1){return false;}
        std::array<char,104> frame{};
        return ::recv(ends_[0],frame.data(),frame.size(),MSG_DONTWAIT)==static_cast<ssize_t>(frame.size())&&
            std::string_view(frame.data(),frame.size())==expected_attachment_;
    }
    void disconnect(){close(ends_[0]);}
private:
    static void close(int& fd){if(fd>=0){(void)::close(fd);fd=-1;}}
    std::array<int,2> ends_{};
    std::string expected_attachment_;
};

class WriterAuthorityOwner : public BranchOwner {
protected:
    void SetUp() override {
        if(::getuid()||::getgid()||::geteuid()||::getegid()){
            GTEST_SKIP()<<"requires an isolated UID/GID 0 broker test";
        }
        BranchOwner::SetUp();
        h.stop();
        file_test::put(registry_root.path/"registry.json",*encode_config_branch_registry(bootstrap));
        broker=std::make_shared<manager::linux::ConfigBranchBrokerAuthority>(admin(),id(10),h.authority);
        start_owner();
    }
    void start_owner(){h.make_owner({},"local",broker);h.start();}
    update::RootBranchWriteScope scope(update::RootBranchWrite action,std::uint64_t revision,unsigned operation=30) const {
        return {action,plan,file_test::identifier(operation),file_test::identifier(operation+10000),file_test::identifier(10),
            bootstrap.registry_id,bootstrap.reset_epoch,
            plan.source_branch_id,bootstrap.reset_generation,revision,plan.expected_source};
    }
    void wait_invalid(const update::RootJobBrokerLease& lease){
        const auto until=Clock::now()+500ms;
        while(lease.valid()&&Clock::now()<until){std::this_thread::sleep_for(2ms);}
        ASSERT_FALSE(lease.valid());
    }
    std::shared_ptr<manager::linux::ConfigBranchBrokerAuthority> broker;
};

TEST_F(WriterAuthorityOwner, ScopedWriterRequiresDurableHoldAndStaleResetCannotUnfreezeSource) {
    using Write=update::RootBranchWrite;
    EXPECT_EQ(hold().outcome,OwnerOutcome::denied);
    EXPECT_EQ(submit().outcome,OwnerOutcome::denied);
    {
        WriterPeer obsolete;
        const auto wrong_version=obsolete.negotiate(scope(Write::hold_source,1),true);
        EXPECT_EQ(wrong_version.error,update::RootJobBrokerError::denied);
        EXPECT_FALSE(wrong_version.lease);
    }
    {
        WriterPeer peer;
        const auto grant=peer.negotiate(scope(Write::prepare,1));
        ASSERT_TRUE(grant.lease&&broker->attach(grant.lease));
        EXPECT_EQ(prepare().outcome,OwnerOutcome::conflict);
        EXPECT_EQ(factory->creates.load(),0U);
        peer.disconnect();
        wait_invalid(*grant.lease);
    }
    {
        WriterPeer peer;
        const auto grant=peer.negotiate(scope(Write::hold_source,1));
        ASSERT_TRUE(grant.lease);
        EXPECT_FALSE(grant.lease->writer_attached());
        ASSERT_TRUE(broker->attach(grant.lease));
        EXPECT_TRUE(peer.acknowledged());
        EXPECT_FALSE(grant.lease->acknowledge_writer_attachment());
        EXPECT_EQ(hold(2).outcome,OwnerOutcome::denied);
        auto wrong=h.request(OwnerAction::hold_branch_source,30,operator_two());
        wrong.expected=&plan.expected_source;wrong.branch_plan=&plan;wrong.branch_registry_revision=1;
        EXPECT_EQ(h.owner->submit(wrong).outcome,OwnerOutcome::denied);
        wrong.auth=admin();wrong.trace_id=id(11111);
        EXPECT_EQ(h.owner->submit(wrong).outcome,OwnerOutcome::denied);
        ASSERT_EQ(h.wait(hold()).outcome,OwnerOutcome::saved);
        EXPECT_EQ(submit().outcome,OwnerOutcome::denied);
        EXPECT_EQ(h.wait(h.save_async("held source",h.version(),601)).outcome,OwnerOutcome::busy);
        peer.disconnect();
        wait_invalid(*grant.lease);
    }
    h.stop();
    start_owner();
    ASSERT_TRUE(h.status().source_maintenance);
    {
        WriterPeer peer;
        const auto grant=peer.negotiate(scope(Write::prepare,2));
        ASSERT_TRUE(grant.lease&&broker->attach(grant.lease));
        const auto saved=prepare();
        ASSERT_EQ(saved.outcome,OwnerOutcome::saved);
        EXPECT_TRUE(saved.branch_verified);
        peer.disconnect();
        wait_invalid(*grant.lease);
    }
    const auto held=maintenance();
    ASSERT_TRUE(held.branch_maintenance);
    {
        WriterPeer peer;
        auto wrong_reset=scope(Write::release_source,held.branch_registry_revision,32);
        ++wrong_reset.reset_generation;
        const auto grant=peer.negotiate(std::move(wrong_reset));
        ASSERT_TRUE(grant.lease&&broker->attach(grant.lease));
        EXPECT_EQ(release().outcome,OwnerOutcome::conflict);
        EXPECT_TRUE(h.status().source_maintenance);
        peer.disconnect();
        wait_invalid(*grant.lease);
    }
    {
        WriterPeer peer;
        const auto grant=peer.negotiate(scope(Write::release_source,held.branch_registry_revision,32));
        ASSERT_TRUE(grant.lease&&broker->attach(grant.lease));
        auto wrong=h.request(OwnerAction::release_branch_source,33);
        wrong.expected=&plan.expected_source;wrong.branch_plan=&plan;
        EXPECT_EQ(h.owner->submit(wrong).outcome,OwnerOutcome::denied);
        EXPECT_EQ(release().outcome,OwnerOutcome::saved);
        EXPECT_FALSE(h.status().source_maintenance);
    }
}

TEST_F(BranchOwner, RevocationAfterHoldReplaceCannotUnfreezeOnFailure) {
    permit->hold_allowed.store(true);bool revoked=false;
    journal_faults->observe=[&](auto method,auto,bool after){
        if(method=="replace"&&after&&!revoked&&std::filesystem::exists(registry_root.path/"registry.json")) {
            const auto state=decode_config_branch_registry(file_test::get(registry_root.path/"registry.json"));
            if(state&&state->maintenance){revoked=true;permit->live.store(false);}
        }
    };
    EXPECT_EQ(h.wait(hold()).outcome,OwnerOutcome::cancelled);ASSERT_TRUE(revoked);EXPECT_TRUE(h.status().source_maintenance);
    journal_faults->observe={};permit->live.store(true);restart();EXPECT_TRUE(h.status().source_maintenance);
    const auto before=h.version();EXPECT_EQ(h.wait(h.save_async("forbidden",before,604)).outcome,OwnerOutcome::busy);
    EXPECT_EQ(h.wait(hold()).outcome,OwnerOutcome::loaded);
}
TEST_F(BranchOwner, UncertainReleaseKeepsFenceUntilActualRegistryReconciliation) {
    permit->hold_allowed.store(true);permit->release_allowed.store(true);ASSERT_EQ(h.wait(hold()).outcome,OwnerOutcome::saved);
    bool injected=false;journal_faults->fault=[&](auto method,auto,bool after)->std::optional<FileError>{
        if(method=="replace"&&after&&!injected){injected=true;return FileError::io;}return {};
    };
    EXPECT_EQ(release().outcome,OwnerOutcome::indeterminate);ASSERT_TRUE(injected);EXPECT_TRUE(h.status().source_maintenance);
    const auto current=h.version();EXPECT_EQ(h.wait(h.save_async("unknown",current,605)).outcome,OwnerOutcome::busy);
    journal_faults->fault={};const auto observed=maintenance();ASSERT_TRUE(observed.branch_maintenance->release);
    EXPECT_FALSE(h.status().source_maintenance);EXPECT_EQ(release().outcome,OwnerOutcome::loaded);
    EXPECT_EQ(h.wait(h.save_async("reconciled",current,606)).outcome,OwnerOutcome::saved);
}
TEST_F(BranchOwner, MaintenanceQueryDoesNotExposeOtherPrincipalContext) {
    permit->hold_allowed.store(true);ASSERT_EQ(h.wait(hold()).outcome,OwnerOutcome::saved);
    auto other=h.request(OwnerAction::query_branch_maintenance,30,operator_two());
    const auto denied=h.call(other);EXPECT_EQ(denied.outcome,OwnerOutcome::denied);EXPECT_FALSE(denied.branch_maintenance);
}
TEST_F(BranchOwner, UnknownRegistryCannotLeaveQueuedApplyDispatchable) {
    ASSERT_EQ(prepare().outcome,OwnerOutcome::saved);h.sessions();ASSERT_EQ(h.apply_start().outcome,OwnerOutcome::accepted);
    journal_faults->fault=[](auto method,auto,bool after)->std::optional<FileError>{if(method=="read"&&!after){return FileError::io;}return {};};
    EXPECT_EQ(maintenance().outcome,OwnerOutcome::unavailable);EXPECT_EQ(h.status().readiness,ConfigReadiness::recovery_required);
    EXPECT_FALSE(h.owner->take_apply(peer(Participant::site),{Participant::site,id(50)}));
    EXPECT_EQ(h.status().apply_phase,ApplyPhase::failed);
    journal_faults->fault={};EXPECT_EQ(maintenance().outcome,OwnerOutcome::loaded);
    EXPECT_EQ(h.status().readiness,ConfigReadiness::ready);EXPECT_EQ(h.apply_start().outcome,OwnerOutcome::accepted);
}
TEST_F(BranchOwner, SourceChangedOutsideOwnerWhileStoppedCannotReopenWritable) {
    permit->hold_allowed.store(true);ASSERT_EQ(h.wait(hold()).outcome,OwnerOutcome::saved);h.stop();
    {
        FileConfigStore external(file_test::files(h.root));ASSERT_EQ(external.open("local").outcome,StoreOutcome::loaded);
        h.site["display_name"]="unexpected external edit";const auto desired=h.validated_candidate();
        ASSERT_EQ(external.commit_audited(desired,external.current()->version,file_test::identifier(701),
            {file_test::identifier(10),ChangeSource::local_cli,file_test::identifier(10701)}).outcome,StoreOutcome::saved);
    }
    restart();EXPECT_TRUE(h.status().source_maintenance);EXPECT_EQ(h.status().readiness,ConfigReadiness::recovery_required);
    const auto actual=h.version();EXPECT_EQ(h.wait(h.save_async("must reject",actual,702)).outcome,OwnerOutcome::busy);
    permit->release_allowed.store(true);EXPECT_EQ(release().outcome,OwnerOutcome::conflict);EXPECT_TRUE(h.status().source_maintenance);
}
TEST_F(BranchOwner, UncertainPreparedPublishReopensWithoutRepeatingCopy) {
    unsigned syncs=0; bool injected=false;
    journal_faults->fault=[&](auto method,auto,bool after)->std::optional<FileError> {
        if (!injected && method=="sync" && !after && ++syncs==3) { injected=true; return FileError::io; } return {};
    };
    const auto result=prepare(); ASSERT_TRUE(injected); EXPECT_EQ(result.outcome,OwnerOutcome::indeterminate); EXPECT_FALSE(result.branch_verified);
    journal_faults->fault={}; restart(); const auto recovered=query();
    EXPECT_EQ(recovered.outcome,OwnerOutcome::loaded); EXPECT_TRUE(recovered.branch_verified); EXPECT_EQ(factory->creates.load(),1U);
}
TEST_F(BranchOwner, StopDuringCopyLeavesPreparingAndNeverReplaysPartialRoot) {
    Gate gate; BoundaryStop cleanup{h,gate};
    factory->faults->observe=[&](auto method,auto,bool after){if (method=="reserved_append"&&after) { gate.block(); }};
    auto pending=submit(); ASSERT_EQ(pending.outcome,OwnerOutcome::accepted); gate.wait(); h.owner->request_stop(); gate.release();
    EXPECT_EQ(h.wait(std::move(pending)).outcome,OwnerOutcome::cancelled);
    factory->faults->observe={}; restart(); const auto unknown=query();
    EXPECT_EQ(unknown.outcome,OwnerOutcome::indeterminate); EXPECT_FALSE(unknown.branch_verified); ASSERT_TRUE(unknown.branch);
    EXPECT_FALSE(unknown.branch->prepared); EXPECT_EQ(factory->creates.load(),1U);
    EXPECT_EQ(prepare().outcome,OwnerOutcome::indeterminate); EXPECT_EQ(factory->creates.load(),1U);
}
TEST_F(BranchOwner, RevokedLeaseDuringCopyCannotPublishReceipt) {
    Gate gate; BoundaryStop cleanup{h,gate};
    factory->faults->observe=[&](auto method,auto,bool after){if (method=="reserved_append"&&after) { gate.block(); }};
    auto pending=submit(); gate.wait(); permit->live.store(false); gate.release();
    EXPECT_EQ(h.wait(std::move(pending)).outcome,OwnerOutcome::cancelled);
    factory->faults->observe={}; permit->live.store(true);
    const auto status=query(); EXPECT_EQ(status.outcome,OwnerOutcome::indeterminate); EXPECT_FALSE(status.branch_verified);
}
TEST_F(BranchOwner, AuditCheckRunsBeforeOpeningAnotherActorsTarget) {
    ASSERT_EQ(prepare().outcome,OwnerOutcome::saved); const auto opened=factory->existing.load();
    const auto denied=query(operator_two()); EXPECT_EQ(denied.outcome,OwnerOutcome::denied); EXPECT_FALSE(denied.branch);
    EXPECT_EQ(factory->existing.load(),opened);
}
TEST_F(BranchOwner, QueryRejectsTamperedTargetAndDoesNotRepairIt) {
    ASSERT_EQ(prepare().outcome,OwnerOutcome::saved);
    const auto manifest=branches_root.path/plan.target_branch_id/"generations"/plan.bindings[0].target_generation_id/"site.json";
    file_test::put(manifest,"{}\n"); const auto before=file_test::get(manifest);
    const auto rejected=query(); EXPECT_FALSE(rejected.branch_verified); EXPECT_NE(rejected.outcome,OwnerOutcome::loaded);
    EXPECT_EQ(file_test::get(manifest),before); EXPECT_EQ(factory->creates.load(),1U);
}
TEST_F(BranchOwner, CoherentRegistryPlanSwapFailsAgainstActualTargetManifest) {
    ASSERT_EQ(prepare().outcome,OwnerOutcome::saved);
    const auto path=registry_root.path/"registry.json"; auto record=Json::parse(file_test::get(path));
    record["jobs"][0]["plan"]["job_id"]=file_test::identifier(999);
    const auto altered=decode_config_branch_plan(record["jobs"][0]["plan"].dump()); ASSERT_TRUE(altered);
    record["jobs"][0]["prepared"]["plan_sha256"]=hash(*encode_config_branch_plan(*altered));
    file_test::put(path,record.dump(2)+'\n');
    const auto result=query(); EXPECT_FALSE(result.branch_verified); EXPECT_EQ(result.outcome,OwnerOutcome::conflict);
}
TEST_F(BranchOwner, RetainedBranchResultsHaveIndependentBoundedCredits) {
    ASSERT_EQ(prepare().outcome,OwnerOutcome::saved);
    std::vector<std::shared_ptr<const ConfigBranchJob>> held;
    for (std::size_t i=0;i<config_branch_result_limit;++i) { auto result=query(); ASSERT_TRUE(result.branch); held.push_back(result.branch); }
    const auto opened=factory->existing.load(); EXPECT_EQ(query().outcome,OwnerOutcome::busy);
    EXPECT_EQ(factory->existing.load(),opened);
    held.erase(held.begin()); EXPECT_EQ(query().outcome,OwnerOutcome::loaded);
}
TEST_F(BranchOwner, PendingResetInvalidatesPreparedJobBeforePurgeAndPersistsAcrossRestart) {
    ASSERT_EQ(prepare().outcome,OwnerOutcome::saved);
    h.stop(); auto environment=std::make_shared<reset_test::LabResetEnvironment>(h); environment->site_state->stall_purge.store(true);
    h.reset_environment=environment; h.start(); const auto version=h.version();
    auto pending=h.owner->factory_reset(reset_test::request(version,60)); ASSERT_EQ(pending.outcome,OwnerOutcome::accepted);
    const auto until=Clock::now()+3s;
    while (Clock::now()<until && environment->safety->purges.load()==0) { std::this_thread::sleep_for(2ms); }
    ASSERT_GT(environment->safety->purges.load(),0U);
    h.owner->request_stop(); const auto stopped=h.wait(std::move(pending)); EXPECT_NE(stopped.outcome,OwnerOutcome::reset_completed);
    h.stop();
    const auto record=decode_config_branch_registry(file_test::get(registry_root.path/"registry.json")); ASSERT_TRUE(record); ASSERT_TRUE(record->barrier);
    EXPECT_FALSE(config_branch_job_eligible(*record,record->jobs[0]));
    environment->site_state->stall_purge.store(false); h.start();
    const auto complete=Clock::now()+5s;
    bool factory_ready=false;
    while (Clock::now()<complete) {
        auto view=h.view();
        if (view.lease && view.lease.view().version() && view.lease.view().version()->config_epoch!=version.config_epoch) { factory_ready=true;break; }
        std::this_thread::sleep_for(5ms);
    }
    ASSERT_TRUE(factory_ready);
    // Recovery may finish source purge without the old job authorization;
    // an explicit fresh lease reconciles the persisted registry barrier.
    const auto current=h.version(); auto reconcile=h.request(OwnerAction::reconcile_branches,61); reconcile.expected=&current;
    const auto repaired=h.call(reconcile);
    EXPECT_TRUE(repaired.outcome==OwnerOutcome::saved || repaired.outcome==OwnerOutcome::loaded);
    const auto old=query(); EXPECT_FALSE(old.branch_eligible); EXPECT_FALSE(old.branch_verified);
}
TEST_F(BranchOwner, CompleteTargetWithoutReceiptRecoversAfterRestartWithoutPayloadReplay) {
    orphan_complete_target(); EXPECT_EQ(query().outcome,OwnerOutcome::indeterminate); const auto creates=factory->creates.load();
    unsigned confirms=0;
    factory->faults->observe=[&](auto method,auto,bool after) {
        if (method=="write"||method=="reserved_append"||method=="mkdir"||method=="reserve") { throw std::runtime_error("recovery copied data"); }
        if (method=="confirm_existing"&&after) { ++confirms; }
    };
    const auto result=recover(); ASSERT_EQ(result.outcome,OwnerOutcome::saved); ASSERT_TRUE(result.branch); ASSERT_TRUE(result.branch->prepared);
    EXPECT_TRUE(result.branch->prepared->recovered); EXPECT_TRUE(result.branch_verified); EXPECT_EQ(confirms,1U);
    EXPECT_EQ(factory->creates.load(),creates);
    EXPECT_EQ(recover().outcome,OwnerOutcome::loaded); EXPECT_EQ(confirms,1U);
    factory->faults->observe={}; restart(); EXPECT_EQ(query().outcome,OwnerOutcome::loaded);
}
TEST_F(BranchOwner, ExplicitRecoveryCannotInitializeAnUnknownJobOrRepairPartialTarget) {
    EXPECT_NE(recover().outcome,OwnerOutcome::saved); EXPECT_EQ(factory->creates.load(),0U);
    EXPECT_FALSE(std::filesystem::exists(registry_root.path/"registry.json"));
    orphan_complete_target();
    const auto path=branches_root.path/plan.target_branch_id/"generations"/plan.bindings[0].target_generation_id/"site.json";
    std::filesystem::remove(path); EXPECT_NE(recover().outcome,OwnerOutcome::saved); EXPECT_FALSE(std::filesystem::exists(path));
    const auto status=query(); EXPECT_EQ(status.outcome,OwnerOutcome::indeterminate); EXPECT_FALSE(status.branch->prepared);
}
TEST_F(BranchOwner, SourceChangedAndLeaseRevokedBlockReceiptRecovery) {
    orphan_complete_target(); permit->live.store(false); EXPECT_EQ(submit(OwnerAction::recover_branch).outcome,OwnerOutcome::denied);
    permit->live.store(true); const auto current=h.version();
    ASSERT_EQ(h.wait(h.save_async("changed after crash",current,71)).outcome,OwnerOutcome::saved);
    EXPECT_EQ(recover().outcome,OwnerOutcome::conflict); EXPECT_FALSE(query().branch->prepared);
}
TEST_F(BranchOwner, RecoveryDoesNotRecreateMissingOwnerLock) {
    orphan_complete_target(); const auto lock=branches_root.path/plan.target_branch_id/"owner.lock";
    ASSERT_TRUE(std::filesystem::remove(lock)); const auto creates=factory->creates.load();
    EXPECT_NE(recover().outcome,OwnerOutcome::saved); EXPECT_FALSE(std::filesystem::exists(lock));
    EXPECT_EQ(factory->creates.load(),creates);
    const auto pending=query(); ASSERT_TRUE(pending.branch); EXPECT_FALSE(pending.branch->prepared);
}
TEST_F(BranchOwner, PreparedQueryDoesNotRecreateMissingOwnerLock) {
    ASSERT_EQ(prepare().outcome,OwnerOutcome::saved); const auto lock=branches_root.path/plan.target_branch_id/"owner.lock";
    ASSERT_TRUE(std::filesystem::remove(lock)); EXPECT_FALSE(query().branch_verified);
    EXPECT_FALSE(std::filesystem::exists(lock)); EXPECT_EQ(factory->creates.load(),1U);
}
TEST_F(BranchOwner, RevocationAfterExistingAllocationCannotPublishRecoveredReceipt) {
    orphan_complete_target();
    factory->faults->observe=[&](auto method,auto,bool after){if(method=="confirm_existing"&&after) { permit->live.store(false); }};
    EXPECT_EQ(recover().outcome,OwnerOutcome::cancelled);
    factory->faults->observe={}; permit->live.store(true);
    const auto pending=query(); ASSERT_TRUE(pending.branch); EXPECT_FALSE(pending.branch->prepared);
    EXPECT_EQ(factory->creates.load(),1U);
}
namespace mc=sbk::edge::ipc::manager_config;
ipc::Uuid wire_id(unsigned value) {
    ipc::Uuid out{}; for (std::size_t i=out.size();i>0;--i) { out[i-1]=static_cast<std::uint8_t>(value&255U);value>>=8U; } return out;
}
ipc::ProfileHash wire_hash(std::string_view text) {
    ipc::ProfileHash out{};unsigned size=0;
    if (EVP_Digest(text.data(),text.size(),out.data(),&size,EVP_sha256(),nullptr)!=1 || size!=out.size()) { throw std::runtime_error("IPC fixture hash failed"); }
    return out;
}
ipc::Uuid wire_uuid(std::string_view raw) {
    if(raw.size()!=32){throw std::runtime_error("fixture UUID");}ipc::Uuid out{};
    auto digit=[](char c)->unsigned {if(c>='0'&&c<='9'){return static_cast<unsigned>(c-'0');}if(c>='a'&&c<='f'){return static_cast<unsigned>(c-'a'+10);}throw std::runtime_error("fixture UUID");};
    for(std::size_t i=0;i<out.size();++i){out[i]=static_cast<std::uint8_t>((digit(raw[2*i])<<4U)|digit(raw[2*i+1]));}return out;
}
mc::Version wire_version(const ConfigVersion& value) {return {wire_uuid(value.store_id),value.binding_id,wire_uuid(value.config_epoch),value.revision,wire_uuid(value.generation_id)};}

TEST_F(BranchOwner, FencedWanVerifiesFactoryBaselineAndRestoresOnlyTheSelectedBranch) {
    ASSERT_EQ(prepare().outcome, OwnerOutcome::saved);
    const auto inactive_root = branches_root.path / plan.target_branch_id;
    const auto inactive = inactive_root / "bindings/local.json";
    const auto inactive_bytes = file_test::get(inactive);
    const auto inactive_network = inactive_root / "generations" / plan.bindings[0].target_generation_id / "network.json";
    const auto inactive_network_bytes = file_test::get(inactive_network);
    ASSERT_FALSE(inactive_bytes.empty());
    ASSERT_FALSE(inactive_network_bytes.empty());
    const auto original = h.version();
    h.stop();
    h.allow_network_v2_lab = true;
    h.authority->network_v2_compatible.store(true);
    h.network = Json::parse(file_test::get(std::filesystem::path(SBK_EDGE_SOURCE_ROOT) /
        "tests/fixtures/config/site/network-vp02-recovery.json"));
    h.cow_wan_write = CowWanWriteAdmission{plan.source_branch_id, original.store_id, original.binding_id, original.config_epoch, permit};
    h.start();
    const auto saved = h.wait(h.save_async("WAN fixture", original, 730));
    ASSERT_EQ(saved.outcome, OwnerOutcome::saved);
    ASSERT_TRUE(saved.version);
    const auto baseline = *saved.version;
    h.stop();
    const auto baseline_bytes = file_test::get(h.root / "generations" / baseline.generation_id / "network.json");
    ASSERT_FALSE(baseline_bytes.empty());
    file_test::TempRoot journal;
    WanWorkflow workflow(journal.path, h.authority, h.hardware, admin(), peer(Participant::site), true,
        WanWorkflowFence{permit, Clock::now() + 120s, hash(baseline_bytes)});
    h.make_owner({}, baseline.binding_id, workflow.authority());
    h.start();
    const ParticipantSession site{Participant::site, id(734)}, network{Participant::network, id(735)};
    auto registration = h.request(OwnerAction::register_session, 736);
    registration.session = &site;
    ASSERT_EQ(h.call(registration).outcome, OwnerOutcome::accepted);
    registration.session = &network;
    registration.operation_id = id(737);
    registration.session_lifetime = std::make_shared<detail::ParticipantLifetime>(Clock::now() + 12s, true);
    ASSERT_EQ(h.call(registration).outcome, OwnerOutcome::accepted);
    workflow.start(h.owner, site);

    const auto delivery = [&](std::uint64_t revision) {
        const auto deadline = Clock::now() + 3s;
        while (Clock::now() < deadline) {
            auto lease = h.owner->take_apply(peer(Participant::network), network);
            if (lease && lease.envelope().version().revision == revision) { return lease; }
            std::this_thread::sleep_for(10ms);
        }
        return ApplyLease{};
    };
    const auto sha = h.hardware->sha256();
    const auto half = wire_uuid(std::string_view(sha).substr(0, 32));
    const auto rest = wire_uuid(std::string_view(sha).substr(32));
    ipc::ProfileHash hardware{};
    std::ranges::copy(half, hardware.begin());
    std::ranges::copy(rest, hardware.begin() + 16);
    const auto sample = [&](const ApplyEnvelope& applied, std::uint64_t sequence) {
        const auto now = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count();
        return std::make_shared<mc::NetworkObservation>(mc::NetworkObservation{wire_version(applied.version()),
            hardware, sequence, now, {{"eth_wan", mc::ObservedIpv4Address{192, 0, 2, 2}, 24,
                mc::ObservedIpv4Address{192, 0, 2, 1}, {}}, {"eth_lan", mc::ObservedIpv4Address{198, 51, 100, 2}, 24, {}, {}}},
            mc::ObservedNetworkDns{{}, {}, now}, mc::NetworkPolicyProof{wire_uuid(id_text(applied.apply_id())), true}});
    };
    auto apply_baseline = delivery(baseline.revision);
    ASSERT_TRUE(apply_baseline);
    ASSERT_EQ(h.receipt(apply_baseline.envelope()).outcome, OwnerOutcome::accepted);
    const auto applies_at = Clock::now() + 2s;
    while (h.status().apply_phase == ApplyPhase::applying && Clock::now() < applies_at) { std::this_thread::sleep_for(10ms); }
    ASSERT_EQ(h.status().apply_phase, ApplyPhase::applied);
    ASSERT_FALSE(workflow.baseline_verified(h.view().lease.view()));
    ASSERT_FALSE(h.view().lease.view().confirmed_version());
    auto wrong = sample(apply_baseline.envelope(), 1);
    wrong->policy->tunnel_open = false;
    workflow.observe(std::move(wrong));
    ASSERT_FALSE(workflow.baseline_verified(h.view().lease.view()));
    workflow.observe(sample(apply_baseline.envelope(), 2));
    apply_baseline = {};
    const auto confirm_at = Clock::now() + 1s;
    while (!workflow.baseline_verified(h.view().lease.view()) && Clock::now() < confirm_at) {
        std::this_thread::sleep_for(10ms);
    }
    ASSERT_TRUE(workflow.baseline_verified(h.view().lease.view()));
    EXPECT_EQ(h.version(), baseline);
    EXPECT_FALSE(std::filesystem::exists(journal.path / "wan-operations.json"));

    const auto etag = mc::wan_etag(wire_version(baseline), hardware);
    ASSERT_TRUE(etag.successful());
    const mc::WanOperationRequest submit{wire_uuid(file_test::identifier(740)), "operator", *etag.value,
        mc::Ethernet{"eth_wan", mc::EthernetRole::wan, mc::Dhcp{}}};
    EXPECT_FALSE(workflow.request(submit, Clock::now() + 2s));
    auto candidate = delivery(baseline.revision + 1);
    const mc::WanOperationRequest query{submit.operation, submit.account, {}, {}};
    if (!candidate) {
        const auto reply = workflow.request(submit, Clock::now() + 1s);
        const auto* operation = reply ? std::get_if<mc::WanOperationReply>(&*reply) : nullptr;
        FAIL() << "candidate revision=" << h.version().revision << " state="
               << (operation ? static_cast<int>(operation->state) : -1)
               << " journal=" << file_test::get(journal.path / "wan-operations.json");
    }
    ASSERT_EQ(h.receipt(candidate.envelope(), 1, ReceiptOutcome::failed).outcome, OwnerOutcome::accepted);
    candidate = {};
    const auto restored = delivery(baseline.revision + 2);
    ASSERT_TRUE(restored);
    ASSERT_EQ(h.receipt(restored.envelope()).outcome, OwnerOutcome::accepted);
    workflow.observe(sample(restored.envelope(), 3));
    const auto deadline = Clock::now() + 3s;
    std::optional<mc::WanOperationReply> final;
    while (Clock::now() < deadline) {
        const auto status = workflow.request(query, Clock::now() + 1s);
        if (status) {
            const auto* reply = std::get_if<mc::WanOperationReply>(&*status);
            if (reply && reply->state == mc::WanOperationState::rolled_back) { final = *reply; break; }
        }
        std::this_thread::sleep_for(10ms);
    }
    ASSERT_TRUE(final);
    EXPECT_EQ(final->candidate_revision, baseline.revision + 1);
    EXPECT_EQ(final->restored_revision, baseline.revision + 2);
    auto verified = h.view();
    ASSERT_TRUE(verified.lease.view().confirmed_version());
    EXPECT_EQ(*verified.lease.view().confirmed_version(), restored.envelope().version());
    EXPECT_EQ(verified.lease.view().version()->store_id, baseline.store_id);
    const auto& ports = verified.lease.view().network()->ethernet;
    const auto wan = std::ranges::find(ports, config::EthernetRole::wan, &config::EthernetConfig::role);
    ASSERT_NE(wan, ports.end());
    ASSERT_TRUE(wan->ipv4 && wan->ipv4->static_config);
    EXPECT_EQ(wan->ipv4->static_config->address, "192.0.2.2");
    EXPECT_EQ(file_test::get(inactive), inactive_bytes);
    EXPECT_EQ(file_test::get(inactive_network), inactive_network_bytes);
    permit->live.store(false);
    const auto closed = workflow.request(submit, Clock::now() + 1s);
    ASSERT_TRUE(closed);
    EXPECT_EQ(std::get<mc::WanOperationReply>(*closed).state, mc::WanOperationState::unavailable);
    workflow.stop();
}
std::int64_t monotonic_ns() { return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count(); }
class BranchIpc : public BranchOwner {
protected:
    std::atomic<std::shared_ptr<ConfigOwner>> exported;
    std::atomic<bool> allow_rpc{true},other_actor{};
    bool root_principal{};
    std::shared_ptr<mc::Handler> adapter;
    unsigned requests=600;
    ConfigBranchIpcOptions options(std::chrono::milliseconds window=storage::config_branch_prepare_max_window) {
        return {[this]{return exported.load();},[this](auto principal,OwnerAction)->std::optional<AuthContext> {
            if (!allow_rpc.load() || (principal!="updater"&&!(root_principal&&principal=="root"))) { return {}; } return other_actor.load()?operator_two():admin();
        },{},window};
    }
    void SetUp() override { BranchOwner::SetUp();exported.store(h.owner);adapter=make_config_branch_ipc_adapter(options()); }
    void TearDown() override { if(adapter) {adapter->closed();} exported.store({});adapter.reset();BranchOwner::TearDown(); }
    mc::BranchRequest command(mc::BranchAction action=mc::BranchAction::prepare) {
        const auto encoded=encode_config_branch_plan(plan);if (!encoded) {throw std::runtime_error("IPC plan fixture failed");}
        if(action==mc::BranchAction::query||action==mc::BranchAction::query_maintenance){return {action,wire_id(30),{},{},wire_hash(*encoded)};}
        mc::BranchRequest q{action,wire_id(30),wire_id(10030),*encoded,wire_hash(*encoded)};
        if(action==mc::BranchAction::hold_source){q.registry_revision=1;q.active_expected=wire_version(plan.expected_source);}
        if(action==mc::BranchAction::release_source){q.operation=wire_id(32);q.trace=wire_id(10032);q.active_expected=wire_version(h.version());}
        return q;
    }
    mc::RequestContext context() {const auto now=monotonic_ns();return {"updater",wire_id(500),wire_id(++requests),now,now+2'000'000'000,false,false};}
    mc::Payload call(const mc::BranchRequest& q) {
        auto ctx=context();
        while (Clock::now()<Clock::time_point{std::chrono::nanoseconds{ctx.deadline_ns}}) {
            ctx.now_ns=monotonic_ns();auto result=adapter->handle(ctx,q);if(result) {return std::move(*result);}
            std::this_thread::sleep_for(1ms);
        }
        throw std::runtime_error("IPC adapter timed out");
    }
    mc::BranchReply snapshot(mc::BranchAction action=mc::BranchAction::query) {
        const auto until=Clock::now()+5s;
        while(Clock::now()<until) {
            auto result=call(command(action));
            if (const auto* value=std::get_if<mc::BranchReply>(&result)) {return *value;}
            const auto* error=std::get_if<mc::Error>(&result);
            if(!error || error->code!=ipc::ErrorCode::busy) {throw std::runtime_error("IPC snapshot refused");}
            std::this_thread::sleep_for(1ms);
        }
        throw std::runtime_error("IPC native job did not finish");
    }
    void expect_error(const mc::Payload& value,ipc::ErrorCode code) {
        const auto* error=std::get_if<mc::Error>(&value);ASSERT_TRUE(error);EXPECT_EQ(error->code,code);
    }
    void restart_exported() {exported.store({});restart();exported.store(h.owner);}
    void orphan() {exported.store({});orphan_complete_target();exported.store(h.owner);}
    void idle() {
        const auto until=Clock::now()+5s;
        while(Clock::now()<until) {adapter->tick(monotonic_ns());if(h.owner->diagnostics().completion_objects==0) {return;}std::this_thread::sleep_for(1ms);}
        throw std::runtime_error("IPC jobs did not drain");
    }
};
TEST_F(BranchIpc, AdmissionThenActualQueryAndRestartPreserveOwnerAndContext) {
    const auto source=h.version();const auto admitted=call(command());const auto* ack=std::get_if<mc::BranchReply>(&admitted);
    ASSERT_TRUE(ack);EXPECT_EQ(ack->disposition,mc::BranchDisposition::admitted);EXPECT_FALSE(ack->record);
    const auto ready=snapshot();ASSERT_TRUE(ready.record);ASSERT_TRUE(ready.record->prepared);EXPECT_TRUE(ready.record->verified);
    EXPECT_EQ(ready.producer,ack->producer);EXPECT_EQ(ready.record->trace,wire_id(10030));EXPECT_EQ(h.version(),source);
    EXPECT_EQ(ready.record->prepared->limits.retained_generations,16U);EXPECT_FALSE(ready.record->prepared->recovered);
    EXPECT_EQ(factory->creates.load(),1U);restart_exported();const auto fresh=snapshot();
    EXPECT_NE(fresh.producer,ready.producer);ASSERT_TRUE(fresh.record);EXPECT_TRUE(fresh.record->verified);EXPECT_EQ(factory->creates.load(),1U);
}
TEST_F(BranchIpc, MalformedDigestNonCanonicalOrMismatchedOperationNeverCreatesTarget) {
    auto q=command();q.plan_sha256->front()^=1U;expect_error(call(q),ipc::ErrorCode::bad_request);
    q=command();q.plan->push_back(' ');q.plan_sha256=wire_hash(*q.plan);expect_error(call(q),ipc::ErrorCode::bad_request);
    q=command();q.operation=wire_id(99);expect_error(call(q),ipc::ErrorCode::bad_request);
    q=command();q.trace.reset();expect_error(call(q),ipc::ErrorCode::bad_request);
    q=command(mc::BranchAction::query);q.plan="{}";expect_error(call(q),ipc::ErrorCode::bad_request);
    EXPECT_FALSE(std::filesystem::exists(registry_root.path/"registry.json"));EXPECT_EQ(factory->creates.load(),0U);
}
TEST_F(BranchIpc, SourceHoldAndReleaseExposeActualWorkerTupleWithoutChangingConfig) {
    permit->hold_allowed.store(true);permit->release_allowed.store(true);const auto before=h.version();
    const auto admitted=call(command(mc::BranchAction::hold_source));ASSERT_TRUE(std::holds_alternative<mc::BranchReply>(admitted));
    EXPECT_EQ(std::get<mc::BranchReply>(admitted).disposition,mc::BranchDisposition::admitted);
    const auto held=snapshot(mc::BranchAction::query_maintenance);ASSERT_TRUE(held.maintenance);EXPECT_TRUE(held.maintenance->source_verified);
    EXPECT_EQ(held.maintenance->expected,wire_version(before));EXPECT_EQ(held.maintenance->active,wire_version(before));EXPECT_EQ(held.registry_revision,2U);
    EXPECT_EQ(h.wait(h.save_async("forbidden",before,1001)).outcome,OwnerOutcome::busy);
    ASSERT_TRUE(std::holds_alternative<mc::BranchReply>(call(command())));EXPECT_TRUE(snapshot().record->verified);
    ASSERT_TRUE(std::holds_alternative<mc::BranchReply>(call(command(mc::BranchAction::release_source))));
    const auto released=snapshot(mc::BranchAction::query_maintenance);ASSERT_TRUE(released.maintenance->release);EXPECT_FALSE(released.maintenance->source_verified);
    EXPECT_EQ(released.maintenance->release->operation,wire_id(32));EXPECT_EQ(h.version(),before);
}
TEST_F(BranchIpc, LostAdmissionAndOwnerRestartNeverReleaseDurableSourceHold) {
    permit->hold_allowed.store(true);ASSERT_TRUE(std::holds_alternative<mc::BranchReply>(call(command(mc::BranchAction::hold_source))));
    adapter->closed();const auto held=snapshot(mc::BranchAction::query_maintenance);ASSERT_TRUE(held.maintenance);EXPECT_TRUE(held.maintenance->source_verified);
    restart_exported();const auto rebooted=snapshot(mc::BranchAction::query_maintenance);ASSERT_TRUE(rebooted.maintenance);
    EXPECT_NE(rebooted.producer,held.producer);EXPECT_EQ(rebooted.maintenance,held.maintenance);EXPECT_TRUE(h.status().source_maintenance);
    ASSERT_TRUE(std::holds_alternative<mc::BranchReply>(call(command(mc::BranchAction::hold_source))));
    EXPECT_EQ(snapshot(mc::BranchAction::query_maintenance).registry_revision,held.registry_revision);
}
TEST_F(BranchIpc, MaintenanceWireDoesNotBypassNativeAuthorityOrExpectedVersion) {
    expect_error(call(command(mc::BranchAction::hold_source)),ipc::ErrorCode::forbidden);
    permit->hold_allowed.store(true);auto wrong=command(mc::BranchAction::hold_source);++wrong.active_expected->revision;
    expect_error(call(wrong),ipc::ErrorCode::bad_request);
    EXPECT_FALSE(std::filesystem::exists(registry_root.path/"registry.json"));
    wrong=command(mc::BranchAction::hold_source);wrong.registry_revision=0;expect_error(call(wrong),ipc::ErrorCode::bad_request);
}
TEST_F(BranchIpc, UnknownIsActualMissingRecordAndNeverMasksCorruptRegistry) {
    const auto empty=snapshot();EXPECT_EQ(empty.disposition,mc::BranchDisposition::unknown);EXPECT_FALSE(empty.record);
    EXPECT_FALSE(std::filesystem::exists(registry_root.path/"registry.json"));
    file_test::put(registry_root.path/"registry.json","bad JSON");
    expect_error(call(command(mc::BranchAction::query)),ipc::ErrorCode::view_unavailable);
}
TEST_F(BranchIpc, DedicatedAuthorizationAndWorkerActorAclRunBeforeTargetIo) {
    allow_rpc.store(false);expect_error(call(command()),ipc::ErrorCode::forbidden);EXPECT_EQ(factory->creates.load(),0U);
    allow_rpc.store(true);ASSERT_TRUE(std::holds_alternative<mc::BranchReply>(call(command())));
    const auto saved=snapshot();ASSERT_TRUE(saved.record);ASSERT_TRUE(saved.record->verified);
    const auto opened=factory->existing.load();other_actor.store(true);
    expect_error(call(command(mc::BranchAction::query)),ipc::ErrorCode::forbidden);EXPECT_EQ(factory->existing.load(),opened);
}
TEST_F(BranchIpc, CompleteOrphanRecoveryUsesNativeExistingFilesAndNoPayloadReplay) {
    orphan();factory->faults->observe=[](auto method,auto,bool) {
        if(method=="write"||method=="reserved_append"||method=="mkdir"||method=="reserve") {throw std::runtime_error("unexpected recovery payload write");}
    };
    ASSERT_TRUE(std::holds_alternative<mc::BranchReply>(call(command(mc::BranchAction::recover))));const auto result=snapshot();
    factory->faults->observe={};ASSERT_TRUE(result.record);ASSERT_TRUE(result.record->prepared);
    EXPECT_TRUE(result.record->verified);EXPECT_TRUE(result.record->prepared->recovered);EXPECT_EQ(factory->creates.load(),1U);
}
TEST_F(BranchIpc, RevokedNativeLeaseAfterAdmissionCannotBecomeVerified) {
    Gate gate;BoundaryStop cleanup{h,gate};
    factory->faults->observe=[&](auto method,auto,bool after){if(method=="reserved_append"&&after){gate.block();}};
    ASSERT_TRUE(std::holds_alternative<mc::BranchReply>(call(command())));gate.wait();permit->live.store(false);gate.release();
    const auto result=snapshot();factory->faults->observe={};ASSERT_TRUE(result.record);
    EXPECT_EQ(result.disposition,mc::BranchDisposition::indeterminate);EXPECT_FALSE(result.record->verified);EXPECT_FALSE(result.record->prepared);
}
TEST_F(BranchIpc, PendingReadRejectsChangedAuthSessionAndExpiredDeadline) {
    Gate gate;BoundaryStop cleanup{h,gate};
    journal_faults->observe=[&](auto method,auto,bool after){if(method=="list"&&!after){gate.block();}};
    auto ctx=context();const auto q=command(mc::BranchAction::query);EXPECT_FALSE(adapter->handle(ctx,q));gate.wait();
    other_actor.store(true);ctx.now_ns=monotonic_ns();const auto changed=adapter->handle(ctx,q);ASSERT_TRUE(changed);
    expect_error(*changed,ipc::ErrorCode::forbidden);gate.release();
    (void)h.call(h.request(OwnerAction::query_operation,901));journal_faults->observe={};
    ctx=context();ctx.deadline_ns=ctx.now_ns;const auto expired=adapter->handle(ctx,q);ASSERT_TRUE(expired);expect_error(*expired,ipc::ErrorCode::deadline_expired);
}
TEST_F(BranchIpc, OwnerReplacementDoesNotReissueAnOldPendingQuery) {
    auto ctx=context();const auto q=command(mc::BranchAction::query);EXPECT_FALSE(adapter->handle(ctx,q));
    (void)h.call(h.request(OwnerAction::query_operation,900)); // Serial barrier: old query is now terminal.
    restart_exported();ctx.now_ns=monotonic_ns();const auto changed=adapter->handle(ctx,q);ASSERT_TRUE(changed);
    expect_error(*changed,ipc::ErrorCode::view_changed);EXPECT_EQ(snapshot().disposition,mc::BranchDisposition::unknown);
}
TEST_F(BranchIpc, ExpectedPlanDigestAndActualTargetTamperCannotReturnVerified) {
    ASSERT_TRUE(std::holds_alternative<mc::BranchReply>(call(command())));
    const auto saved=snapshot();ASSERT_TRUE(saved.record);ASSERT_TRUE(saved.record->verified);
    auto q=command(mc::BranchAction::query);q.plan_sha256->front()^=1U;expect_error(call(q),ipc::ErrorCode::view_changed);
    file_test::put(branches_root.path/plan.target_branch_id/"generations"/plan.bindings[0].target_generation_id/"site.json","{}\n");
    const auto result=snapshot();ASSERT_TRUE(result.record);EXPECT_FALSE(result.record->verified);EXPECT_EQ(result.disposition,mc::BranchDisposition::indeterminate);
}
class AllBranchPermit final : public BranchPreparationLease {
public:
    bool valid() const noexcept override {return true;}
    bool registry_write_allowed() const noexcept override {return true;}
    bool permits(const ConfigBranchForkPlan& p) const noexcept override {return valid_config_branch_plan(p);}
};
TEST_F(BranchIpc, FourTrackedWritesStayBoundedAcrossTransportClose) {
    exported.store({});h.stop();h.authority->branch_lease=std::make_shared<AllBranchPermit>();h.start();exported.store(h.owner);
    Gate gate;BoundaryStop cleanup{h,gate};
    factory->faults->observe=[&](auto method,auto,bool after){if(method=="reserve"&&!after){gate.block();}};
    auto first=command();ASSERT_TRUE(std::holds_alternative<mc::BranchReply>(call(first)));gate.wait();
    expect_error(call(first),ipc::ErrorCode::busy);expect_error(call(command(mc::BranchAction::query)),ipc::ErrorCode::busy);
    for(unsigned i=1;i<4;++i) {
        plan.operation_id=file_test::identifier(30+i);plan.job_id=file_test::identifier(31+i);
        plan.target_branch_id=file_test::identifier(401+10*i);plan.target_store_id=file_test::identifier(402+10*i);
        plan.target_config_epoch=file_test::identifier(403+10*i);plan.bindings[0].target_generation_id=file_test::identifier(410+10*i);
        auto q=command();q.operation=wire_id(30+i);q.trace=wire_id(10030+i);ASSERT_TRUE(std::holds_alternative<mc::BranchReply>(call(q)));
    }
    adapter->closed();expect_error(call(first),ipc::ErrorCode::busy);gate.release();idle();factory->faults->observe={};
    EXPECT_EQ(factory->creates.load(),4U);
}
TEST_F(BranchIpc, ShortNativeDeadlineLeavesNoPreparedReceiptAfterDelayedCopy) {
    adapter=make_config_branch_ipc_adapter(options(500ms));Gate gate;BoundaryStop cleanup{h,gate};
    factory->faults->observe=[&](auto method,auto,bool after){if(method=="reserved_append"&&after){gate.block();}};
    ASSERT_TRUE(std::holds_alternative<mc::BranchReply>(call(command())));gate.wait();std::this_thread::sleep_for(600ms);gate.release();
    const auto result=snapshot();factory->faults->observe={};ASSERT_TRUE(result.record);EXPECT_FALSE(result.record->verified);EXPECT_FALSE(result.record->prepared);
}
TEST_F(BranchIpc, RealZeroMqAdmissionQueryAndColdOwnerUseActualStorage) {
    file_test::TempRoot endpoint,keys;
    struct Mask {mode_t previous{::umask(0177)};~Mask(){::umask(previous);}} mask;
    ipc::create_lab_keypair(keys.path,"server");ipc::create_lab_keypair(keys.path,"updater");
    mc::ServerOptions settings;settings.directory=endpoint.path;settings.secret_key=keys.path/"server.secret";settings.handler=adapter;
    settings.peers={{keys.path/"updater.public","updater",static_cast<unsigned>(mc::Role::branch_operator)}};
    settings.enable_config_branches=true;settings.resource_profile=ipc::ResourceProfile::low_memory_256_mib;
    mc::Server server(settings);server.start();
    mc::ClientOptions options;options.directory=endpoint.path;options.secret_key=keys.path/"updater.secret";options.public_key=keys.path/"updater.public";
    options.server_key=keys.path/"server.public";options.offer_config_branches=true;options.required_features={std::string(mc::config_branches_v1)};
    mc::Client client(options);const auto admitted=client.call(command(),Clock::now()+2s);ASSERT_TRUE(admitted.value);
    ASSERT_TRUE(std::holds_alternative<mc::BranchReply>(admitted.value->payload));EXPECT_FALSE(std::get<mc::BranchReply>(admitted.value->payload).record);
    std::optional<mc::BranchReply> observed;const auto until=Clock::now()+5s;
    while(Clock::now()<until) {
        const auto result=client.call(command(mc::BranchAction::query),Clock::now()+2s);ASSERT_TRUE(result.value);
        if(const auto* value=std::get_if<mc::BranchReply>(&result.value->payload)){observed=*value;break;}
        ASSERT_TRUE(std::holds_alternative<mc::Error>(result.value->payload));EXPECT_EQ(std::get<mc::Error>(result.value->payload).code,ipc::ErrorCode::busy);
        std::this_thread::sleep_for(1ms);
    }
    ASSERT_TRUE(observed);ASSERT_TRUE(observed->record);EXPECT_TRUE(observed->record->verified);server.stop();client.stop();
    restart_exported();mc::Server cold_server(settings);cold_server.start();mc::Client cold_client(options);
    const auto cold=cold_client.call(command(mc::BranchAction::query),Clock::now()+2s);ASSERT_TRUE(cold.value);
    const auto* reply=std::get_if<mc::BranchReply>(&cold.value->payload);ASSERT_TRUE(reply);ASSERT_TRUE(reply->record);
    EXPECT_TRUE(reply->record->verified);EXPECT_NE(reply->producer,observed->producer);EXPECT_EQ(factory->creates.load(),1U);
}
// Lab-only issuer. Production startup must derive this from actual kernel,
// verified running executable and protected committed install context.
class LabBootAuthority final : public ConfigBranchBootAuthority {
public:
    explicit LabBootAuthority(ConfigBranchBootIdentity identity):ConfigBranchBootAuthority(std::move(identity)) {}
    std::atomic<bool> active{true};
    bool valid() const noexcept override {return active.load();}
};
class BranchStartup : public BranchOwner {
protected:
    ConfigBranchSelections selected;
    ConfigVersion original;
    std::optional<std::string> hardware_override;
    file_test::TempRoot selection_root;
    bool persisted_selection{};
    bool maintenance_on_startup{};
    void SetUp() override {
        BranchOwner::SetUp();original=h.version();
        if(maintenance_on_startup){permit->hold_allowed.store(true);if(h.wait(hold()).outcome!=OwnerOutcome::saved){throw std::runtime_error("source hold failed");}}
        const auto prepared=prepare();
        if(prepared.outcome!=OwnerOutcome::saved||!prepared.branch||!prepared.branch->prepared){throw std::runtime_error("startup prepare failed");}
        const auto target=config_branch_target_version(plan,"local");
        if(!target){throw std::runtime_error("startup target missing");}
        selected={file_test::identifier(900),bootstrap.registry_id,1,{
            {"A",std::string(64,'a'),0,{}, {},plan.source_branch_id,bootstrap.reset_epoch,1,original,{}},
            {"B",plan.target_release_sha256,1,file_test::identifier(901),plan.job_id,plan.target_branch_id,bootstrap.reset_epoch,1,*target,
                ConfigBranchPreparedReference{plan.operation_id,prepared.branch->prepared->plan_sha256}}}};
        h.stop();h.branches.reset();
    }
    std::shared_ptr<const ConfigBranchSelectionDocument> document() {
        if(persisted_selection){
            ConfigBranchSelectionStore store(file_test::files(selection_root.path));const auto loaded=store.open();
            if(!loaded.document){throw std::runtime_error("persisted selection missing");}return loaded.document;
        }
        const auto raw=encode_config_branch_selections(selected);
        if(!raw){throw std::runtime_error("startup selection invalid");}
        const auto parsed=parse_config_branch_selections(*raw);
        if(!parsed.document){throw std::runtime_error("startup selection parse failed");}return parsed.document;
    }
    ConfigBranchBootIdentity identity(std::string slot="B") {
        const auto& row=selected.slots.at(slot=="A"?0:1);
        return {file_test::identifier(902),std::move(slot),row.release_sha256,row.install_generation,row.install_operation_id,row.job_id,document()->sha256()};
    }
    ConfigBranchStartupResult open(std::shared_ptr<LabBootAuthority> authority={},std::string slot="B") {
        if(!authority){authority=std::make_shared<LabBootAuthority>(identity(std::move(slot)));}
        StoreLimits limits;limits.retained_generations=16;
        ConfigBranchStartupOptions options{
            std::make_unique<ConfigBranchRegistry>(std::make_unique<file_test::FaultFiles>(file_test::files(registry_root.path),journal_faults)),factory,
            plan.source_branch_id,[this]{auto files=platform::linux::open_existing_durable_files(h.root);return BranchFilesOpen{files.error,std::move(files.files)};},
            hardware_override.value_or(h.hardware->sha256()),limits,limits};
        return open_config_branch_startup(std::move(options),document(),std::move(authority));
    }
    void run_owner(ConfigBranchStartupResult result) {
        if(!result.authority||!result.authority->valid()||!result.store){throw std::runtime_error("startup authority lost");}
        h.branches=std::move(result.branches);
        h.owner=std::make_shared<ConfigOwner>(std::move(result.store),h.hardware,h.authority,h.resources,
            OwnerOptions{"local",{},false,h.branches},std::make_unique<CounterIds>(h.ids));h.start();
    }
};
TEST_F(BranchStartup, SavedBReopensAcrossOwnerRestartAndFallbackAIsUnchanged) {
    file_test::TempRoot root_context;
    {
        auto initial=selected;initial.slots.resize(1);
        ConfigBranchSelectionStore store(file_test::files(selection_root.path));
        ASSERT_EQ(store.commit(0,initial).outcome,StoreOutcome::saved);
    }
    {
        {auto root=file_test::files(root_context.path);}
        const auto& source=selected.slots[0];
        const ConfigInstallContext context{file_test::identifier(903),1,{{source.slot,source.release_sha256,0,{}, {}}}};
        file_test::put(root_context.path/"install-context.json",*encode_config_install_context(context));
        update::RootConfigPublisher publisher(file_test::files(root_context.path),file_test::files(selection_root.path));
        const auto publication=publisher.publish({source.slot,1,1,selected.slots[1]});
        ASSERT_EQ(publication.outcome,StoreOutcome::saved);ASSERT_TRUE(publication.selection);
        EXPECT_EQ(publication.selection->selections().revision,2U);
    }
    persisted_selection=true;
    auto boot=open();ASSERT_EQ(boot.outcome,StoreOutcome::loaded);ASSERT_TRUE(boot.version);
    const auto b=*boot.version;EXPECT_EQ(b.revision,1U);EXPECT_NE(b.store_id,original.store_id);
    run_owner(std::move(boot));EXPECT_EQ(h.version(),b);
    ASSERT_EQ(h.wait(h.save_async("saved on B",b,950)).outcome,OwnerOutcome::saved);
    const auto saved=h.version();EXPECT_EQ(saved.revision,2U);h.stop();h.branches.reset();
    {
        auto reboot=open();ASSERT_EQ(reboot.outcome,StoreOutcome::loaded);EXPECT_EQ(reboot.version,saved);
        const auto& docs=reboot.store->current()->files;
        const auto site=std::find_if(docs.begin(),docs.end(),[](const auto& d){return d.name=="site.json";});
        ASSERT_NE(site,docs.end());EXPECT_EQ(Json::parse(site->bytes).at("display_name"),"saved on B");
        run_owner(std::move(reboot));EXPECT_EQ(h.version(),saved);h.stop();h.branches.reset();
    }
    auto fallback=open({},"A");ASSERT_EQ(fallback.outcome,StoreOutcome::loaded);EXPECT_EQ(fallback.version,original);
    EXPECT_EQ(factory->creates.load(),1U);
}
class BranchHeldStartup : public BranchStartup {
    void SetUp() override {maintenance_on_startup=true;BranchStartup::SetUp();}
};
TEST_F(BranchHeldStartup, ChildCanSaveWhileParentIsFrozenAndRootCanReleaseFromChild) {
    run_owner(open());EXPECT_FALSE(h.status().source_maintenance);const auto b=h.version();
    ASSERT_EQ(h.wait(h.save_async("child config",b,960)).outcome,OwnerOutcome::saved);
    const auto saved=h.version();h.stop();h.branches.reset();
    run_owner(open({},"A"));EXPECT_TRUE(h.status().source_maintenance);EXPECT_EQ(h.version(),original);
    EXPECT_EQ(h.wait(h.save_async("blocked parent",original,961)).outcome,OwnerOutcome::busy);
    h.stop();h.branches.reset();run_owner(open());EXPECT_EQ(h.version(),saved);EXPECT_FALSE(h.status().source_maintenance);
    permit->release_allowed.store(true);ASSERT_EQ(release().outcome,OwnerOutcome::saved);
    h.stop();h.branches.reset();run_owner(open({},"A"));EXPECT_FALSE(h.status().source_maintenance);
    EXPECT_EQ(h.wait(h.save_async("released parent",original,962)).outcome,OwnerOutcome::saved);
}
TEST_F(BranchHeldStartup, ReopenedSourceReleasesItsExactHoldOnceAndKeepsChildData) {
    run_owner(open());const auto child=h.version();
    ASSERT_EQ(h.wait(h.save_async("before rollback",child,963)).outcome,OwnerOutcome::saved);
    const auto saved=h.version();h.stop();h.branches.reset();
    run_owner(open({},"A"));ASSERT_TRUE(h.status().source_maintenance);ASSERT_EQ(h.version(),original);
    auto denied=h.request(OwnerAction::release_branch_source,32);
    denied.expected=&original;denied.branch_plan=&plan;
    EXPECT_EQ(h.owner->submit(denied).outcome,OwnerOutcome::denied);
    permit->release_allowed.store(true);
    ASSERT_EQ(release().outcome,OwnerOutcome::saved);
    EXPECT_EQ(release().outcome,OwnerOutcome::loaded);
    EXPECT_EQ(release(33).outcome,OwnerOutcome::conflict);
    EXPECT_FALSE(h.status().source_maintenance);
    ASSERT_EQ(h.wait(h.save_async("after rollback",original,964)).outcome,OwnerOutcome::saved);
    h.stop();h.branches.reset();
    const auto retained=open();ASSERT_EQ(retained.outcome,StoreOutcome::loaded);
    EXPECT_EQ(retained.version,saved);
}
TEST_F(BranchStartup, BootSlotReleaseGenerationOperationJobAndRawSelectionAreBound) {
    const auto correct=identity();
    for(unsigned i=0;i<7;++i){auto bad=correct;
        if(i==0){bad.slot="unknown";}if(i==1){bad.release_sha256=std::string(64,'f');}
        if(i==2){++bad.install_generation;}if(i==3){bad.install_operation_id=file_test::identifier(998);}
        if(i==4){bad.job_id=file_test::identifier(998);}if(i==5){bad.selection_sha256=std::string(64,'f');}if(i==6){bad.boot_id=std::string(32,'0');}
        SCOPED_TRACE(i);const auto failed=open(std::make_shared<LabBootAuthority>(std::move(bad)));
        EXPECT_EQ(failed.outcome,StoreOutcome::conflict);EXPECT_FALSE(failed.store);
    }
}
TEST_F(BranchStartup, RegistryResetNamespaceBarrierAndPreparedReceiptAreChecked) {
    const auto good=selected;
    for(unsigned i=0;i<6;++i){selected=good;
        if(i==0){selected.registry_id=file_test::identifier(997);}if(i==1){++selected.slots[1].reset_generation;}
        if(i==2){selected.slots[1].reset_epoch=file_test::identifier(997);}if(i==3){selected.slots[1].prepared->plan_sha256=std::string(64,'f');}
        if(i==4){selected.slots[1].prepared->operation_id=file_test::identifier(997);}if(i==5){selected.slots[1].prepared.reset();}
        SCOPED_TRACE(i);const auto failed=open();EXPECT_NE(failed.outcome,StoreOutcome::loaded);EXPECT_FALSE(failed.store);
    }
    selected=good;
    {
        ConfigBranchRegistry registry(file_test::files(registry_root.path));ASSERT_EQ(registry.open().outcome,StoreOutcome::loaded);
        ASSERT_EQ(registry.fence_reset({plan.source_branch_id,file_test::identifier(980),original,
            {file_test::identifier(981),ChangeSource::service,file_test::identifier(982)}}).outcome,StoreOutcome::saved);
    }
    EXPECT_EQ(open().outcome,StoreOutcome::maintenance);
}
TEST_F(BranchStartup, MissingSelectedRootAndEmptyRootNeverProvisionOrFallBack) {
    const auto root=branches_root.path/plan.target_branch_id;
    // Test-owned scratch only. Preserve the factory container and source A.
    std::filesystem::remove_all(root);
    EXPECT_EQ(open().outcome,StoreOutcome::recovery_required);EXPECT_FALSE(std::filesystem::exists(root));
    {auto empty=factory->open(plan.target_branch_id,BranchFilesMode::create);ASSERT_TRUE(empty.files);}
    EXPECT_EQ(open().outcome,StoreOutcome::recovery_required);
    EXPECT_EQ(std::distance(std::filesystem::directory_iterator(root),std::filesystem::directory_iterator{}),1);
    EXPECT_EQ(open({},"A").version,original);
}
TEST_F(BranchStartup, ActualProfileAndInitialGenerationMismatchReject) {
    hardware_override=std::string(64,'f');
    EXPECT_EQ(open().outcome,StoreOutcome::conflict);hardware_override.reset();
    selected.slots[0].initial_version.generation_id=file_test::identifier(999);
    EXPECT_EQ(open({},"A").outcome,StoreOutcome::conflict);
    selected.slots[0].initial_version=original;
    selected.slots[1].initial_version.generation_id=file_test::identifier(999);
    EXPECT_EQ(open().outcome,StoreOutcome::conflict);
}
TEST_F(BranchStartup, RevocationDuringFileOpenAndRegistryReplacementAreFenced) {
    auto authority=std::make_shared<LabBootAuthority>(identity());
    factory->faults->observe=[&](auto method,auto,bool after){if(method=="read"&&after){authority->active.store(false);}};
    EXPECT_EQ(open(authority).outcome,StoreOutcome::cancelled);factory->faults->observe={};
    authority->active.store(true);unsigned registry_reads=0;
    journal_faults->observe=[&](auto method,auto path,bool after){
        if(method=="read"&&path=="registry.json"&&after&&++registry_reads==1){
            auto raw=Json::parse(file_test::get(registry_root.path/"registry.json"));
            raw["revision"]=std::to_string(std::stoull(raw["revision"].get<std::string>())+1);
            file_test::put(registry_root.path/"registry.json",raw.dump());
        }
    };
    EXPECT_EQ(open(authority).outcome,StoreOutcome::conflict);journal_faults->observe={};
}
TEST_F(BranchStartup, ActualRegistryIoFailureAndPreRevocationCannotReturnAStore) {
    auto authority=std::make_shared<LabBootAuthority>(identity());authority->active.store(false);
    EXPECT_EQ(open(authority).outcome,StoreOutcome::cancelled);authority->active.store(true);
    unsigned reads=0;journal_faults->fault=[&](auto method,auto path,bool after)->std::optional<FileError>{
        if(method=="read"&&path=="registry.json"&&!after&&++reads==2){return FileError::io;}return {};
    };
    const auto failed=open(authority);EXPECT_EQ(failed.outcome,StoreOutcome::io_failed);EXPECT_FALSE(failed.store);
    journal_faults->fault={};
}
class ActivationReplyFault final : public mc::Handler {
public:
    explicit ActivationReplyFault(std::shared_ptr<mc::Handler> inner):inner_(std::move(inner)) {}
    std::atomic<unsigned> mode{};
    std::atomic<unsigned> source_mode{};
    void tick(std::int64_t now) override {inner_->tick(now);}
    void closed() noexcept override {inner_->closed();}
    std::optional<mc::Payload> handle(const mc::RequestContext& ctx,const mc::Payload& request) override {
        auto result=inner_->handle(ctx,request);auto* reply=result?std::get_if<mc::BranchReply>(&*result):nullptr;
        if(reply&&reply->maintenance){auto& source=*reply->maintenance;
            switch(source_mode.load()){
            case 1:source.job=wire_id(999);break;
            case 2:reply->plan_sha256->front()^=1U;break;
            case 3:++source.expected.revision;++source.active.revision;break;
            case 4:source.release=mc::BranchMaintenanceRelease{wire_id(998),wire_id(997)};source.source_verified=false;break;
            case 5:source.source_verified=false;break;
            case 6:source.source_branch=wire_id(999);source.active_branch=source.source_branch;break;
            case 7:source.actor=wire_id(999);break;
            case 8:source.trace=wire_id(999);break;
            case 9:source.reset_epoch=wire_id(999);break;
            case 10:++source.reset_generation;break;
            case 11:reply->producer=wire_id(999);break;
            case 12:reply->sampled_ns-=2'000'000'000;break;
            case 13:reply->sampled_ns+=2'000'000'000;break;
            default:break;
            }return result;
        }
        if(!reply||!reply->record||!reply->record->prepared){return result;}
        switch(mode.load()){
        case 1:reply->record->job=wire_id(999);break;
        case 2:reply->plan_sha256->front()^=1U;break;
        case 3:reply->record->source_branch=wire_id(999);break;
        case 4:++reply->record->prepared->versions[0].revision;break;
        case 5:reply->record->verified=false;break;
        case 6:reply->sampled_ns-=2'000'000'000;break;
        case 7:reply->sampled_ns+=2'000'000'000;break;
        case 8:reply->record->prepared->limits.retained_generations=file_config_max_generations+1;break;
        case 9:reply->producer=wire_id(999);break;
        case 10:reply->record->prepared->limits.retained_generations=0;break;
        case 11:reply->record->prepared->limits.retained_generations=reply->record->prepared->versions.size();break;
        default:break;
        }return result;
    }
private:
    std::shared_ptr<mc::Handler> inner_;
};
class ActivationHostClock final : public platform::linux::HostClockSource {
public:
    std::atomic<std::int64_t> boottime_offset{};
    std::atomic<bool> changed_namespace{};
    std::optional<platform::linux::HostClockSample> sample() const noexcept override {
        auto result=platform::linux::LinuxHostClock{}.sample();
        if(result){result->boottime_ns+=boottime_offset.load();if(changed_namespace.load()){++result->namespace_inode;}}
        return result;
    }
};
class ActivationClock final : public update::UpdateClock {
public:
    std::optional<update::ClockPair> now() const noexcept override {
        struct timespec mono{},boot{};if(::clock_gettime(CLOCK_MONOTONIC,&mono)||::clock_gettime(CLOCK_BOOTTIME,&boot)){return {};}
        return update::ClockPair{mono.tv_sec*1000+mono.tv_nsec/1'000'000,boot.tv_sec*1000+boot.tv_nsec/1'000'000};
    }
};
TEST_F(WriterAuthorityOwner, RootObservesExactDurableRegistryStateThroughActualManagerIpc) {
    using Write=update::RootBranchWrite;
    file_test::TempRoot endpoint,keys;
    ipc::create_lab_keypair(keys.path,"server");
    ipc::create_lab_keypair(keys.path,"root");
    auto adapter=make_config_branch_ipc_adapter({[this]{return h.owner;},
        [](std::string_view principal,OwnerAction)->std::optional<AuthContext>{
            if(principal=="root"){return admin();}
            return {};
        }});
    mc::ServerOptions server_options;
    server_options.directory=endpoint.path;
    server_options.secret_key=keys.path/"server.secret";
    server_options.handler=adapter;
    server_options.enable_config_branches=true;
    server_options.enable_source_maintenance=true;
    server_options.peers={{keys.path/"root.public","root",
        static_cast<unsigned>(mc::Role::branch_operator)|static_cast<unsigned>(mc::Role::source_maintenance_operator)}};
    mc::Server server(server_options);
    {
        struct RestoreMask {mode_t old;~RestoreMask(){::umask(old);}} mask{::umask(0177)};
        server.start();
    }
    mc::ClientOptions client_options;
    client_options.directory=endpoint.path;
    client_options.secret_key=keys.path/"root.secret";
    client_options.public_key=keys.path/"root.public";
    client_options.server_key=keys.path/"server.public";
    update::SourceMaintenanceClient root(client_options);
    ActivationClock clock;
    const auto window=[&]{
        const auto now=clock.now().value();
        return update::UpdateWindow{clock,now,now.monotonic_ms+1800,5,{}};
    };
    const auto canonical=encode_config_branch_plan(plan);
    ASSERT_TRUE(canonical);
    const auto plan_hash=wire_hash(*canonical);
    std::uint64_t committed_revision{};
    {
        WriterPeer peer;
        const auto phase=scope(Write::hold_source,1);
        const auto grant=peer.negotiate(phase);
        ASSERT_TRUE(grant.lease&&broker->attach(grant.lease));
        EXPECT_TRUE(peer.acknowledged());
        const auto denied=root.dispatch(*grant.lease,window());
        EXPECT_EQ(denied.state,update::RootBranchCommandState::not_sent);
        EXPECT_FALSE(h.status().source_maintenance);
        const mc::BranchRequest request{mc::BranchAction::hold_source,wire_id(30),wire_id(10030),
            *canonical,plan_hash,1,wire_version(plan.expected_source)};
        const auto ack=root.call(request,Clock::now()+1s);
        ASSERT_TRUE(ack.value);
        ASSERT_TRUE(std::holds_alternative<mc::BranchReply>(ack.value->payload));
        const auto observed=root.observe(phase,window());
        ASSERT_EQ(observed.state,update::RootBranchCommandState::observed);
        ASSERT_TRUE(observed.observation&&observed.observation->maintenance);
        EXPECT_TRUE(observed.observation->maintenance->source_verified);
        committed_revision=observed.observation->registry_revision;
        EXPECT_EQ(observed.registry_revision,committed_revision);
        peer.disconnect();
        wait_invalid(*grant.lease);
    }
    {
        WriterPeer peer;
        const auto phase=scope(Write::prepare,committed_revision);
        const auto grant=peer.negotiate(phase);
        ASSERT_TRUE(grant.lease&&broker->attach(grant.lease));
        const mc::BranchRequest request{mc::BranchAction::prepare,wire_id(30),wire_id(10030),*canonical,plan_hash};
        const auto ack=root.call(request,Clock::now()+1s);
        ASSERT_TRUE(ack.value);
        ASSERT_TRUE(std::holds_alternative<mc::BranchReply>(ack.value->payload));
        const auto observed=root.observe(phase,window());
        ASSERT_EQ(observed.state,update::RootBranchCommandState::observed);
        ASSERT_TRUE(observed.observation&&observed.observation->record&&observed.observation->record->verified);
        EXPECT_EQ(observed.observation->registry_revision,0U);
        EXPECT_GT(observed.registry_revision,committed_revision);
        auto wrong_trace=phase;
        wrong_trace.trace_id=file_test::identifier(4055);
        EXPECT_EQ(root.observe(wrong_trace,window()).error,update::BranchActivationError::conflict);
        const auto held=maintenance();
        ASSERT_TRUE(held.branch_maintenance);
        committed_revision=held.branch_registry_revision;
        EXPECT_EQ(observed.registry_revision,committed_revision);
        peer.disconnect();
        wait_invalid(*grant.lease);
    }
    {
        const auto phase=scope(Write::release_source,committed_revision,32);
        const mc::BranchRequest request{mc::BranchAction::release_source,wire_id(32),wire_id(10032),
            *canonical,plan_hash,0,wire_version(plan.expected_source)};
        const auto original_registry=file_test::get(registry_root.path/"registry.json");
        const auto expect_refused=[&](const mc::BranchRequest& command,std::string_view stage){
            const auto outer=window();
            testing::internal::CaptureStderr();
            const auto reply=root.call(command,Clock::now()+1s);
            const auto diagnostic=testing::internal::GetCapturedStderr();
            ASSERT_TRUE(reply.value);
            const auto* denied=std::get_if<mc::Error>(&reply.value->payload);
            ASSERT_NE(denied,nullptr);
            EXPECT_EQ(denied->code,ipc::ErrorCode::forbidden);
            EXPECT_NE(diagnostic.find(std::string("authority phase=")+std::string(stage)),std::string::npos);
            EXPECT_NE(diagnostic.find("ipc phase=submit_refused"),std::string::npos);
            EXPECT_EQ(diagnostic.find(phase.operation_id),std::string::npos);
            EXPECT_EQ(diagnostic.find(phase.trace_id),std::string::npos);
            EXPECT_TRUE(outer.live());
            EXPECT_EQ(file_test::get(registry_root.path/"registry.json"),original_registry);
            EXPECT_TRUE(h.status().source_maintenance);
        };
        {
            WriterPeer peer;
            const auto grant=peer.negotiate(phase);
            ASSERT_TRUE(grant.lease&&broker->attach(grant.lease)&&peer.acknowledged());
            auto wrong=request;
            wrong.trace=wire_id(4055);
            expect_refused(wrong,"trace");
            peer.disconnect();
            wait_invalid(*grant.lease);
            expect_refused(request,"lease_revoked_or_unattached");
        }
        {
            WriterPeer peer;
            const auto grant=peer.negotiate(phase,false,"00fa");
            ASSERT_TRUE(grant.lease&&broker->attach(grant.lease)&&peer.acknowledged());
            std::this_thread::sleep_until(grant.lease->deadline());
            expect_refused(request,"lease_expired");
        }
    }
    {
        WriterPeer peer;
        const auto phase=scope(Write::release_source,committed_revision,32);
        const auto grant=peer.negotiate(phase);
        ASSERT_TRUE(grant.lease&&broker->attach(grant.lease));
        const mc::BranchRequest request{mc::BranchAction::release_source,wire_id(32),wire_id(10032),
            *canonical,plan_hash,0,wire_version(plan.expected_source)};
        const auto ack=root.call(request,Clock::now()+1s);
        ASSERT_TRUE(ack.value);
        ASSERT_TRUE(std::holds_alternative<mc::BranchReply>(ack.value->payload));
        const auto observed=root.observe(phase,window());
        ASSERT_EQ(observed.state,update::RootBranchCommandState::observed);
        ASSERT_TRUE(observed.observation&&observed.observation->maintenance&&observed.observation->maintenance->release);
        EXPECT_EQ(observed.observation->maintenance->release->operation,wire_id(32));
        EXPECT_EQ(observed.registry_revision,observed.observation->registry_revision);
        EXPECT_FALSE(h.status().source_maintenance);
    }
}
// Explicit test lease only. Actual Root must supply native maintenance/readers/
// reset/whole-job reservation evidence; no permissive implementation is shipped.
class LabActivationLease final : public update::ConfigBranchActivationLease {
public:
    std::atomic<bool> live{true};
    std::int64_t expiry{std::numeric_limits<std::int64_t>::max()};
    update::BranchActivationError recheck_error{update::BranchActivationError::none};
    bool valid() const noexcept override {return live.load();}
    std::int64_t valid_until_ms() const noexcept override {return expiry;}
    update::BranchActivationError recheck(const update::UpdateWindow& window) const noexcept override {
        return recheck_error==update::BranchActivationError::none?ConfigBranchActivationLease::recheck(window):recheck_error;
    }
    bool permits(const update::ConfigBranchActivationBinding& binding,const ConfigBranchForkPlan& plan,
        const update::PreparedBranchObservation& proof,const update::SourceMaintenanceObservation& source) const noexcept override {
        return live.load()&&binding.job==plan.job_id&&proof.provenance_live()&&source.provenance_live()&&source.reply().maintenance&&
            source.reply().maintenance->actor==wire_id(10)&&source.reply().maintenance->source==mc::BranchChangeSource::local_cli;}
};
class ActivationIpc : public BranchIpc {
protected:
    bool activation_source_hold{true};
    bool activation_prepare{true},maintenance_transport{true};
    file_test::TempRoot endpoint,keys,context_meta,selection_meta;
    ActivationClock clock;
    std::shared_ptr<ActivationHostClock> host_clock=std::make_shared<ActivationHostClock>();
    std::shared_ptr<LabActivationLease> live=std::make_shared<LabActivationLease>();
    std::shared_ptr<ActivationReplyFault> proxy;
    std::shared_ptr<file_test::FaultControl> metadata_faults=std::make_shared<file_test::FaultControl>();
    std::unique_ptr<mc::Server> server;
    std::unique_ptr<update::PreparedBranchClient> reader;
    std::unique_ptr<update::SourceMaintenanceClient> source_reader;
    std::unique_ptr<update::RootConfigPublisher> publisher;
    std::unique_ptr<update::ConfigBranchActivationGate> activation;
    mc::ClientOptions client_options(){
        mc::ClientOptions options;options.directory=endpoint.path;options.secret_key=keys.path/"updater.secret";options.public_key=keys.path/"updater.public";
        options.server_key=keys.path/"server.public";options.clock=host_clock;return options;
    }
    mc::ClientOptions source_options(){auto options=client_options();options.secret_key=keys.path/"root.secret";options.public_key=keys.path/"root.public";return options;}
    void restart_transport(bool branches=true){
        activation.reset();reader.reset();source_reader.reset();if(server){server->stop();}server.reset();
        struct Mask {mode_t previous{::umask(0177)};~Mask(){::umask(previous);}} mask;
        mc::ServerOptions settings;settings.directory=endpoint.path;settings.secret_key=keys.path/"server.secret";settings.handler=proxy;
        settings.peers={{keys.path/"updater.public","updater",static_cast<unsigned>(mc::Role::branch_operator)}};
        if(maintenance_transport){settings.enable_source_maintenance=branches;settings.peers.push_back({keys.path/"root.public","root",
            static_cast<unsigned>(mc::Role::branch_operator)|static_cast<unsigned>(mc::Role::source_maintenance_operator)});}
        settings.enable_config_branches=branches;settings.resource_profile=ipc::ResourceProfile::low_memory_256_mib;
        server=std::make_unique<mc::Server>(settings);server->start();reader=std::make_unique<update::PreparedBranchClient>(client_options());
        source_reader=std::make_unique<update::SourceMaintenanceClient>(source_options());
        activation=std::make_unique<update::ConfigBranchActivationGate>(*publisher,*reader,*source_reader,plan,live);
    }
    update::UpdateWindow window(){const auto sample=clock.now();if(!sample){throw std::runtime_error("activation clock");}return {clock,*sample,sample->monotonic_ms+5000,5,{}};}
    update::ConfigBranchActivationBinding binding(){
        const auto host=host_clock->sample();if(!host){throw std::runtime_error("activation host clock");}
        constexpr char digits[]="0123456789abcdef";std::string boot(32,'0');for(std::size_t i=0;i<host->boot.size();++i){boot[2*i]=digits[host->boot[i]>>4U];boot[2*i+1]=digits[host->boot[i]&15U];}
        return {boot,"slot-a","slot-b",file_test::identifier(910),plan.job_id,plan.target_release_sha256,1,std::string(64,'d'),std::string(64,'e'),std::string(64,'f'),plan.job_id};
    }
    void SetUp() override {
        root_principal=true;BranchIpc::SetUp();
        if(activation_source_hold){permit->hold_allowed.store(true);if(h.wait(hold()).outcome!=OwnerOutcome::saved){throw std::runtime_error("activation source hold");}}
        if(activation_prepare&&prepare().outcome!=OwnerOutcome::saved){throw std::runtime_error("activation native prepare");}
        struct Mask {mode_t previous{::umask(0177)};~Mask(){::umask(previous);}} mask;
        ipc::create_lab_keypair(keys.path,"server");ipc::create_lab_keypair(keys.path,"updater");proxy=std::make_shared<ActivationReplyFault>(adapter);
        if(maintenance_transport){ipc::create_lab_keypair(keys.path,"root");}
        mc::ServerOptions settings;settings.directory=endpoint.path;settings.secret_key=keys.path/"server.secret";settings.handler=proxy;
        settings.peers={{keys.path/"updater.public","updater",static_cast<unsigned>(mc::Role::branch_operator)}};
        if(maintenance_transport){settings.enable_source_maintenance=true;settings.peers.push_back({keys.path/"root.public","root",
            static_cast<unsigned>(mc::Role::branch_operator)|static_cast<unsigned>(mc::Role::source_maintenance_operator)});}
        settings.enable_config_branches=true;settings.resource_profile=ipc::ResourceProfile::low_memory_256_mib;
        server=std::make_unique<mc::Server>(settings);server->start();reader=std::make_unique<update::PreparedBranchClient>(client_options());
        {auto initialized=file_test::files(context_meta.path);}{auto initialized=file_test::files(selection_meta.path);}
        const ConfigInstallContext context{file_test::identifier(920),1,{{"slot-a",std::string(64,'a'),0,{}, {}}}};
        const ConfigBranchSelections selected{file_test::identifier(921),bootstrap.registry_id,1,{
            {"slot-a",std::string(64,'a'),0,{}, {},plan.source_branch_id,bootstrap.reset_epoch,1,plan.expected_source,{}}}};
        file_test::put(context_meta.path/"install-context.json",*encode_config_install_context(context));
        file_test::put(selection_meta.path/"selection.json",*encode_config_branch_selections(selected));
        publisher=std::make_unique<update::RootConfigPublisher>(file_test::files(context_meta.path),
            std::make_unique<file_test::FaultFiles>(file_test::files(selection_meta.path),metadata_faults));
        source_reader=std::make_unique<update::SourceMaintenanceClient>(source_options());
        activation=std::make_unique<update::ConfigBranchActivationGate>(*publisher,*reader,*source_reader,plan,live);
    }
    void TearDown() override {activation.reset();publisher.reset();reader.reset();source_reader.reset();if(server){server->stop();}server.reset();proxy.reset();BranchIpc::TearDown();}
};
class ActivationDefaultRetentionIpc : public ActivationIpc {
protected:
    void SetUp() override {
        branch_retained_generations=StoreLimits{}.retained_generations;
        ActivationIpc::SetUp();
    }
};
TEST_F(ActivationDefaultRetentionIpc, ActualDefaultManagerReceiptCanBeObservedAndActivated) {
    const auto observed=reader->capture(plan,Clock::now()+2s);
    ASSERT_EQ(observed.error,update::BranchActivationError::none)<<observed.stage;
    ASSERT_TRUE(observed.observation&&observed.observation->reply().record&&observed.observation->reply().record->prepared);
    EXPECT_EQ(observed.observation->reply().record->prepared->limits.retained_generations,StoreLimits{}.retained_generations);
    const auto result=activation->prepare(binding(),window());
    ASSERT_EQ(result.error,update::BranchActivationError::none);
    ASSERT_TRUE(result.permit&&result.permit->valid());
    EXPECT_EQ(activation->check(*result.permit,window()),update::BranchActivationError::none);
}
TEST_F(ActivationIpc, ActualWireObservationPublishesThenRechecksAndPinsShortDeadline) {
    const auto before=h.version();const auto root=binding();const auto grant_window=window();
    const auto result=activation->prepare(root,grant_window);ASSERT_EQ(result.error,update::BranchActivationError::none);ASSERT_TRUE(result.permit);
    EXPECT_TRUE(result.permit->valid());EXPECT_LT(result.permit->deadline_ms(),grant_window.deadline_ms);
    EXPECT_EQ(activation->check(*result.permit,window()),update::BranchActivationError::none);
    const auto original_deadline=result.permit->deadline_ms();
    EXPECT_EQ(activation->check(*result.permit,window()),update::BranchActivationError::none);EXPECT_EQ(result.permit->deadline_ms(),original_deadline);
    EXPECT_EQ(h.version(),before);const auto metadata=publisher->inspect();ASSERT_TRUE(metadata.selection);EXPECT_EQ(metadata.selection->selections().slots[1].install_operation_id,root.installation_operation);
    const auto retry=activation->prepare(root,window());ASSERT_EQ(retry.error,update::BranchActivationError::none);EXPECT_EQ(retry.metadata_outcome,StoreOutcome::loaded);
    EXPECT_FALSE(result.permit->valid());ASSERT_TRUE(retry.permit);EXPECT_TRUE(retry.permit->valid());
    auto next_attempt=root;next_attempt.operation=file_test::identifier(911);next_attempt.activation_intent_sha256=std::string(64,'a');
    const auto retry_attempt=activation->prepare(next_attempt,window());ASSERT_EQ(retry_attempt.error,update::BranchActivationError::none);
    EXPECT_EQ(retry_attempt.metadata_outcome,StoreOutcome::loaded);EXPECT_EQ(retry_attempt.permit->binding().installation_operation,root.installation_operation);
}
TEST_F(ActivationIpc, NativeResourceRecheckFencesPublicationAndCapsGrantDeadline) {
    using Error=update::BranchActivationError;
    const auto root=binding();
    live->recheck_error=Error::denied;
    const auto unavailable=activation->prepare(root,window());
    EXPECT_EQ(unavailable.error,Error::denied);
    EXPECT_EQ(unavailable.stage,"native.before_publish");
    EXPECT_FALSE(unavailable.permit);
    const auto initial=publisher->inspect();
    ASSERT_TRUE(initial.selection);
    EXPECT_EQ(initial.selection->selections().slots.size(),1U);

    const auto gate_window=window();
    live->recheck_error=Error::none;
    live->expiry=gate_window.issued.monotonic_ms+500;
    const auto admitted=activation->prepare(root,gate_window);
    ASSERT_EQ(admitted.error,Error::none);
    ASSERT_TRUE(admitted.permit);
    EXPECT_EQ(admitted.permit->deadline_ms(),live->expiry);

    live->recheck_error=Error::conflict;
    std::string_view stage;
    EXPECT_EQ(activation->check(*admitted.permit,window(),&stage),Error::conflict);
    EXPECT_EQ(stage,"final.native");
}
TEST_F(ActivationIpc, ReopeningCompletedMetadataJobRevokesExistingPermit) {
    file_test::TempRoot job_meta;
    activation.reset();
    publisher.reset();
    publisher=std::make_unique<update::RootConfigPublisher>(file_test::files(context_meta.path),
        file_test::files(selection_meta.path),file_test::files(job_meta.path));
    activation=std::make_unique<update::ConfigBranchActivationGate>(*publisher,*reader,*source_reader,plan,live);

    const auto root=binding();
    const auto initial=config_branch_target_version(plan,plan.expected_source.binding_id);
    const auto encoded=encode_config_branch_plan(plan);
    ASSERT_TRUE(initial);
    ASSERT_TRUE(encoded);
    const update::RootConfigPublicationRequest request{root.source_slot,1,1,
        {root.target_slot,root.release_sha256,root.generation,root.installation_operation,root.job,plan.target_branch_id,
         bootstrap.reset_epoch,1,*initial,ConfigBranchPreparedReference{plan.operation_id,hash(*encoded)}}};
    const auto id=file_test::identifier(996);
    const auto reserved=publisher->reserve_job(id,request);
    ASSERT_EQ(reserved.outcome,StoreOutcome::saved);
    ASSERT_TRUE(reserved.reservation);
    const auto result=activation->prepare(root,window());
    ASSERT_EQ(result.error,update::BranchActivationError::none);
    ASSERT_TRUE(result.permit);
    ASSERT_TRUE(result.permit->valid());
    ASSERT_TRUE(reserved.reservation->metadata_complete());

    const auto reopened=publisher->reserve_job(id,request);
    ASSERT_EQ(reopened.outcome,StoreOutcome::loaded);
    ASSERT_TRUE(reopened.reservation);
    EXPECT_NE(reopened.reservation,reserved.reservation);
    EXPECT_TRUE(reopened.reservation->metadata_complete());
    EXPECT_TRUE(live->valid());
    EXPECT_FALSE(result.permit->valid());
    EXPECT_EQ(activation->check(*result.permit,window()),update::BranchActivationError::denied);
    const auto fresh=activation->prepare(root,window());
    ASSERT_EQ(fresh.error,update::BranchActivationError::none);
    ASSERT_TRUE(fresh.permit);
    EXPECT_TRUE(fresh.permit->valid());
}
TEST_F(ActivationIpc, NativeRecordSessionMustMatchResetAndRemainsPinnedToThePermit) {
    file_test::TempRoot job_meta,record_root,wrong_record_root;
    activation.reset();
    publisher.reset();
    publisher=std::make_unique<update::RootConfigPublisher>(file_test::files(context_meta.path),
        file_test::files(selection_meta.path),file_test::files(job_meta.path));
    activation=std::make_unique<update::ConfigBranchActivationGate>(*publisher,*reader,*source_reader,plan,live);

    const auto root=binding();
    const auto initial=config_branch_target_version(plan,plan.expected_source.binding_id);
    const auto encoded=encode_config_branch_plan(plan);
    ASSERT_TRUE(initial);
    ASSERT_TRUE(encoded);
    const update::RootConfigPublicationRequest metadata{root.source_slot,1,1,
        {root.target_slot,root.release_sha256,root.generation,root.installation_operation,root.job,plan.target_branch_id,
         bootstrap.reset_epoch,1,*initial,ConfigBranchPreparedReference{plan.operation_id,hash(*encoded)}}};
    ASSERT_TRUE(publisher->reserve_job(file_test::identifier(996),metadata).reservation);
    const update::RootJobRecordRequest request{{file_test::identifier(997),root.job,root.installation_operation,"A","B",
        root.release_sha256,bootstrap.reset_epoch,1,1},{{"journal",4096}}};
    update::RootJobRecordStore unrelated(file_test::files(wrong_record_root.path));
    auto wrong_request=request;
    wrong_request.scope.reset_generation=2;
    const auto unrelated_job=unrelated.create(wrong_request);
    ASSERT_TRUE(unrelated_job.ok());
    const auto denied=activation->prepare(root,window(),update::ConfigBranchActivationRecords{unrelated_job.session,"A","B"});
    EXPECT_EQ(denied.error,update::BranchActivationError::conflict);
    EXPECT_FALSE(denied.permit);
    const auto unpublished=publisher->inspect();
    ASSERT_TRUE(unpublished.context);
    EXPECT_EQ(unpublished.context->revision,1U);

    update::RootJobRecordStore store(file_test::files(record_root.path));
    const auto job=store.create(request);
    ASSERT_TRUE(job.ok());
    const auto result=activation->prepare(root,window(),update::ConfigBranchActivationRecords{job.session,"A","B"});
    ASSERT_EQ(result.error,update::BranchActivationError::none);
    ASSERT_TRUE(result.permit);
    EXPECT_TRUE(result.permit->valid());
    store.stop();
    EXPECT_FALSE(result.permit->valid());
    EXPECT_EQ(activation->check(*result.permit,window()),update::BranchActivationError::denied);
}
class ActivationBrokerIpc : public ActivationIpc {
protected:
    void SetUp() override {
        if(::getuid()||::getgid()||::geteuid()||::getegid()){
            GTEST_SKIP()<<"requires an isolated UID/GID 0 broker test";
        }
        ActivationIpc::SetUp();
    }
};
TEST_F(ActivationBrokerIpc, OnlyRootSideOwnsThePermitAndPeerExitStopsTheGrant) {
    file_test::TempRoot job_meta,record_root;
    activation.reset();
    publisher.reset();
    publisher=std::make_unique<update::RootConfigPublisher>(file_test::files(context_meta.path),
        file_test::files(selection_meta.path),file_test::files(job_meta.path));
    activation=std::make_unique<update::ConfigBranchActivationGate>(*publisher,*reader,*source_reader,plan,live);
    const auto root=binding();
    const auto initial=config_branch_target_version(plan,plan.expected_source.binding_id);
    const auto encoded=encode_config_branch_plan(plan);
    ASSERT_TRUE(initial&&encoded);
    const auto plan_sha=hash(*encoded);
    const update::RootConfigPublicationRequest metadata{root.source_slot,1,1,
        {root.target_slot,root.release_sha256,root.generation,root.installation_operation,root.job,plan.target_branch_id,
            bootstrap.reset_epoch,1,*initial,ConfigBranchPreparedReference{plan.operation_id,plan_sha}}};
    const auto reserved=publisher->reserve_job(file_test::identifier(996),metadata);
    ASSERT_TRUE(reserved.reservation);
    const update::RootJobRecordRequest request{{file_test::identifier(997),root.job,root.installation_operation,"A","B",
        root.release_sha256,bootstrap.reset_epoch,root.generation,1},{{"journal",4096}}};
    update::RootJobRecordStore store(file_test::files(record_root.path));
    const auto job=store.create(request);
    ASSERT_TRUE(job.ok());
    struct Pair {
        std::array<int,2> descriptors{-1,-1};
        ~Pair(){for(const auto fd:descriptors){if(fd>=0){(void)::close(fd);}}}
    } pair;
    ASSERT_EQ(::socketpair(AF_UNIX,SOCK_SEQPACKET|SOCK_CLOEXEC,0,pair.descriptors.data()),0);
    const int enable=1;
    for(const auto fd:pair.descriptors){ASSERT_EQ(::setsockopt(fd,SOL_SOCKET,SO_PASSCRED,&enable,sizeof(enable)),0);}
    const auto deadline=Clock::now()+4s;
    const update::RootJobBrokerPeer peer{::getpid(),0,0};
    {
        Pair writer_pair;
        ASSERT_EQ(::socketpair(AF_UNIX,SOCK_SEQPACKET|SOCK_CLOEXEC,0,writer_pair.descriptors.data()),0);
        for(const auto fd:writer_pair.descriptors){ASSERT_EQ(::setsockopt(fd,SOL_SOCKET,SO_PASSCRED,&enable,sizeof(enable)),0);}
        const update::RootBranchWriteScope scope{update::RootBranchWrite::prepare,plan,plan.operation_id,
            file_test::identifier(10030),file_test::identifier(10),
            bootstrap.registry_id,bootstrap.reset_epoch,plan.source_branch_id,1,2,plan.expected_source};
        const auto no_readers=update::issue_root_branch_write_lease(writer_pair.descriptors[0],peer,*publisher,reserved.reservation,
            job.session,scope,{},window());
        EXPECT_EQ(no_readers.error,update::RootJobBrokerError::denied);
        EXPECT_FALSE(no_readers.lease);
    }
    auto server=std::async(std::launch::async,[&]{
        return update::issue_root_job_lease(pair.descriptors[0],peer,*publisher,reserved.reservation,job.session,deadline);
    });
    auto manager=update::request_root_job_lease(pair.descriptors[1],peer,plan_sha,deadline);
    const auto issuer=server.get();
    ASSERT_TRUE(manager.lease&&issuer.lease);

    const auto counterfeit=activation->prepare(root,window(),update::ConfigBranchActivationRecords{job.session,"A","B",manager.lease});
    EXPECT_EQ(counterfeit.error,update::BranchActivationError::denied);
    EXPECT_FALSE(counterfeit.permit);
    EXPECT_FALSE(reserved.reservation->metadata_complete());

    const auto authorized=activation->prepare(root,window(),update::ConfigBranchActivationRecords{job.session,"A","B",issuer.lease});
    ASSERT_EQ(authorized.error,update::BranchActivationError::none);
    ASSERT_TRUE(authorized.permit);
    EXPECT_TRUE(authorized.permit->valid());
    manager.lease.reset();
    EXPECT_EQ(activation->check(*authorized.permit,window()),update::BranchActivationError::denied);
    EXPECT_FALSE(authorized.permit->valid());
}
TEST_F(ActivationIpc, BadManagerJobPlanSourceVersionsFreshnessOrCapacityNeverProduceObservation) {
    // Each adversarial response gets a fresh transport: malformed frames can
    // put Client into backoff; low-memory sessions intentionally do not overlap.
    for(const unsigned mode:{1U,2U,3U,4U,5U,6U,7U,8U,10U,11U}){restart_transport();proxy->mode.store(mode);SCOPED_TRACE(mode);
        const auto captured=reader->capture(plan,Clock::now()+2s);EXPECT_NE(captured.error,update::BranchActivationError::none);EXPECT_FALSE(captured.observation);
    }
    proxy->mode.store(0);restart_transport();const auto valid=reader->capture(plan,Clock::now()+2s);EXPECT_EQ(valid.error,update::BranchActivationError::none)<<valid.stage;ASSERT_TRUE(valid.observation)<<valid.stage;
    reader->stop();EXPECT_FALSE(valid.observation->valid());
}
TEST_F(ActivationIpc, MissingRootLeaseDefaultDenyAndWrongJournalBindingCannotPublish) {
    update::ConfigBranchActivationGate denied(*publisher,*reader,*source_reader,plan,std::make_shared<update::ConfigBranchActivationLease>());
    EXPECT_EQ(denied.prepare(binding(),window()).error,update::BranchActivationError::denied);
    for(unsigned mode=0;mode<4;++mode){auto root=binding();if(mode==0){root.job=file_test::identifier(999);}if(mode==1){root.release_sha256=std::string(64,'a');}
        if(mode==2){root.boot=file_test::identifier(999);}if(mode==3){root.activation_intent_sha256=std::string(64,'0');}
        SCOPED_TRACE(mode);const auto failed=activation->prepare(root,window());EXPECT_NE(failed.error,update::BranchActivationError::none);EXPECT_FALSE(failed.permit);
    }
    const auto unchanged=publisher->inspect();ASSERT_TRUE(unchanged.context);EXPECT_EQ(unchanged.context->revision,1U);
}
TEST_F(ActivationIpc, LeaseRevokedAfterPublicationCannotGrantAndSameOperationCanResume) {
    metadata_faults->observe=[&](auto method,auto,bool after){if(method=="replace"&&after){live->live.store(false);}};
    const auto root=binding();const auto failed=activation->prepare(root,window());EXPECT_NE(failed.error,update::BranchActivationError::none);EXPECT_FALSE(failed.permit);
    metadata_faults->observe={};live->live.store(true);const auto retry=activation->prepare(root,window());
    ASSERT_EQ(retry.error,update::BranchActivationError::none);EXPECT_EQ(retry.metadata_outcome,StoreOutcome::loaded);EXPECT_EQ(retry.permit->binding().operation,root.operation);
}
TEST_F(ActivationIpc, PostPublicationMeasurementUsesANewLeaseAndKeepsTheOriginalDeadline) {
    const auto root=binding();const auto admission=window();
    const auto original=live;
    auto fresh=std::make_shared<LabActivationLease>();
    fresh->expiry=admission.issued.monotonic_ms+500;
    unsigned measurements=0;
    const auto result=activation->prepare(root,admission,{},[&]{
        ++measurements;
        const auto committed=publisher->inspect();
        EXPECT_TRUE(committed.context&&committed.context->revision==2);
        original->live.store(false);
        return fresh;
    });
    ASSERT_EQ(result.error,update::BranchActivationError::none)<<result.stage;
    ASSERT_TRUE(result.permit);
    EXPECT_EQ(measurements,1U);
    EXPECT_FALSE(original->valid());
    EXPECT_EQ(result.permit->deadline_ms(),fresh->expiry);
    EXPECT_LE(result.permit->deadline_ms(),admission.deadline_ms);
    EXPECT_EQ(activation->check(*result.permit,window()),update::BranchActivationError::none);
}
TEST_F(ActivationIpc, MissingReusedRevokedOrDeniedFreshLeaseNeverEscapesAsAPermit) {
    for(unsigned mode=0;mode<4;++mode){
        SCOPED_TRACE(mode);
        const auto rejected=activation->prepare(binding(),window(),{},[&]() -> std::shared_ptr<const update::ConfigBranchActivationLease> {
            if(mode==0){return {};}
            if(mode==1){return live;}
            auto fresh=std::make_shared<LabActivationLease>();
            if(mode==2){fresh->live.store(false);}
            else{fresh->recheck_error=update::BranchActivationError::conflict;}
            return fresh;
        });
        EXPECT_NE(rejected.error,update::BranchActivationError::none);
        EXPECT_FALSE(rejected.permit);
    }
}
TEST_F(ActivationIpc, FreshNativeLeaseCannotHideSourceReleaseDuringRemeasurement) {
    auto fresh=std::make_shared<LabActivationLease>();
    const auto result=activation->prepare(binding(),window(),{},[&]{
        permit->release_allowed.store(true);
        EXPECT_EQ(release().outcome,OwnerOutcome::saved);
        return fresh;
    });
    EXPECT_TRUE(fresh->valid());
    EXPECT_NE(result.error,update::BranchActivationError::none);
    EXPECT_FALSE(result.permit);
}
TEST_F(ActivationIpc, ManagerRestartAfterPublicationInvalidatesProducerAndNoPermitEscapes) {
    metadata_faults->observe=[&](auto method,auto,bool after){if(method=="replace"&&after){restart_exported();}};
    const auto failed=activation->prepare(binding(),window());EXPECT_NE(failed.error,update::BranchActivationError::none);EXPECT_FALSE(failed.permit);metadata_faults->observe={};
}
TEST_F(ActivationIpc, TargetTamperAfterPublicationFailsFreshActualManagerQuery) {
    metadata_faults->observe=[&](auto method,auto,bool after){if(method=="replace"&&after){file_test::put(
        branches_root.path/plan.target_branch_id/"generations"/plan.bindings[0].target_generation_id/"site.json","{}\n");}};
    const auto failed=activation->prepare(binding(),window());EXPECT_NE(failed.error,update::BranchActivationError::none);EXPECT_FALSE(failed.permit);metadata_faults->observe={};
}
TEST_F(ActivationIpc, LateMetadataChangeAndExpiredProofFenceAlreadyReturnedPermit) {
    const auto prepared=activation->prepare(binding(),window());ASSERT_TRUE(prepared.permit);
    file_test::put(selection_meta.path/"selection.json",file_test::get(selection_meta.path/"selection.json")+" ");
    EXPECT_EQ(activation->check(*prepared.permit,window()),update::BranchActivationError::metadata);
    std::this_thread::sleep_until(Clock::time_point{std::chrono::milliseconds{prepared.permit->deadline_ms()+1}});
    EXPECT_FALSE(prepared.permit->valid());EXPECT_NE(activation->check(*prepared.permit,window()),update::BranchActivationError::none);
}
TEST_F(ActivationIpc, SuspendOrNamespaceChangeAfterPublicationCannotRefreshProof) {
    metadata_faults->observe=[&](auto method,auto,bool after){if(method=="replace"&&after){host_clock->boottime_offset.store(6'000'000);}};
    const auto failed=activation->prepare(binding(),window());EXPECT_NE(failed.error,update::BranchActivationError::none);EXPECT_FALSE(failed.permit);metadata_faults->observe={};
    host_clock->boottime_offset.store(0);restart_transport();
    const auto observation=reader->capture(plan,Clock::now()+2s);ASSERT_TRUE(observation.observation)<<static_cast<int>(observation.error)<<":"<<observation.stage;host_clock->changed_namespace.store(true);
    EXPECT_EQ(reader->check(*observation.observation),update::BranchActivationError::clock);EXPECT_FALSE(observation.observation->valid());
}
TEST_F(ActivationIpc, MissingRequiredFeatureCannotDowngradeToLegacyQuery) {
    restart_transport(false);const auto result=activation->prepare(binding(),window());EXPECT_NE(result.error,update::BranchActivationError::none);EXPECT_FALSE(result.permit);
    const auto metadata=publisher->inspect();ASSERT_TRUE(metadata.context);EXPECT_EQ(metadata.context->revision,1U);
}
TEST_F(ActivationIpc, LegalSlowMetadataRenewsActualProofBeforeGrantWithoutFsyncInFinalCheck) {
    bool delayed=false;metadata_faults->observe=[&](auto method,auto,bool after){
        if(!delayed&&method=="reserved_finish"&&after){delayed=true;std::this_thread::sleep_for(1100ms);}
    };
    const auto result=activation->prepare(binding(),window());ASSERT_TRUE(delayed);ASSERT_EQ(result.error,update::BranchActivationError::none);ASSERT_TRUE(result.permit);
    unsigned syncs=0;metadata_faults->observe=[&](auto method,auto,bool after){if(method=="sync"&&after){++syncs;}};
    EXPECT_EQ(activation->check(*result.permit,window()),update::BranchActivationError::none);EXPECT_EQ(syncs,0U);
}
TEST_F(ActivationIpc, SourceSelectionNamespaceAndResetMismatchPreventPublication) {
    const auto raw=file_test::get(selection_meta.path/"selection.json");
    for(unsigned mode=0;mode<4;++mode){auto bad=Json::parse(raw);
        if(mode==0){bad["slots"][0]["branch_id"]=file_test::identifier(999);}if(mode==1){bad["slots"][0]["initial_version"]["config_epoch"]=file_test::identifier(999);}
        if(mode==2){bad["slots"][0]["reset_generation"]="2";}if(mode==3){bad["slots"][0]["initial_version"]["revision"]="2";}
        file_test::put(selection_meta.path/"selection.json",bad.dump());SCOPED_TRACE(mode);
        const auto result=activation->prepare(binding(),window());EXPECT_EQ(result.error,update::BranchActivationError::conflict);EXPECT_FALSE(result.permit);
        const auto context=parse_config_install_context(file_test::get(context_meta.path/"install-context.json"));ASSERT_TRUE(context.context);EXPECT_EQ(context.context->revision,1U);
    }
}
TEST_F(ActivationIpc, SourceJobContextResetProducerAndFreshnessCannotBeForgedIntoRootPermit) {
    for(unsigned mode=1;mode<=13;++mode){restart_transport();proxy->source_mode.store(mode);SCOPED_TRACE(mode);
        const auto rejected=activation->prepare(binding(),window());EXPECT_NE(rejected.error,update::BranchActivationError::none);EXPECT_FALSE(rejected.permit);
        const auto metadata=publisher->inspect();ASSERT_TRUE(metadata.context);EXPECT_EQ(metadata.context->revision,1U);
    }
}
TEST_F(ActivationIpc, NativeReleaseAfterPermitIsDetectedByFinalActualManagerRequery) {
    const auto grant=activation->prepare(binding(),window());ASSERT_TRUE(grant.permit);ASSERT_TRUE(grant.permit->valid());
    permit->release_allowed.store(true);ASSERT_EQ(release().outcome,OwnerOutcome::saved);
    EXPECT_TRUE(live->valid()); // A live Lab boolean cannot hide a released source.
    EXPECT_NE(activation->check(*grant.permit,window()),update::BranchActivationError::none);EXPECT_FALSE(grant.permit->valid());
}
TEST_F(ActivationIpc, SourceCallCaptureAndStopInvalidateOldProofWithoutReleasingHold) {
    auto captured=source_reader->capture(plan,Clock::now()+2s);ASSERT_TRUE(captured.observation);EXPECT_TRUE(captured.observation->valid());
    const auto original_until=captured.observation->valid_until_ns();
    EXPECT_EQ(source_reader->recheck(*captured.observation,plan,Clock::now()+2s),update::BranchActivationError::none);
    EXPECT_TRUE(captured.observation->valid());EXPECT_EQ(captured.observation->valid_until_ns(),original_until);
    const auto queried=source_reader->call(command(mc::BranchAction::query_maintenance),Clock::now()+2s);ASSERT_TRUE(queried.value);
    EXPECT_FALSE(captured.observation->valid());captured=source_reader->capture(plan,Clock::now()+2s);ASSERT_TRUE(captured.observation);
    source_reader->stop();EXPECT_FALSE(captured.observation->valid());EXPECT_TRUE(h.status().source_maintenance);
}
TEST_F(ActivationIpc, SourceClockChecksFenceSuspendAndNamespaceChanges) {
    const auto captured=source_reader->capture(plan,Clock::now()+2s);ASSERT_TRUE(captured.observation);
    host_clock->boottime_offset.store(6'000'000);EXPECT_EQ(source_reader->check(*captured.observation),update::BranchActivationError::clock);
    EXPECT_FALSE(captured.observation->valid());host_clock->boottime_offset.store(0);restart_transport();
    const auto fresh=source_reader->capture(plan,Clock::now()+2s);ASSERT_TRUE(fresh.observation);host_clock->changed_namespace.store(true);
    EXPECT_EQ(source_reader->check(*fresh.observation),update::BranchActivationError::clock);EXPECT_FALSE(fresh.observation->valid());
}
class ActivationHeldIpc : public ActivationIpc {
    void SetUp() override {activation_source_hold=true;ActivationIpc::SetUp();}
};
TEST_F(ActivationHeldIpc, HeldSourceSupportsActualIpcQueryAndRootMetadataPublication) {
    const auto source=h.version();ASSERT_TRUE(h.status().source_maintenance);
    const auto prepared=activation->prepare(binding(),window());ASSERT_EQ(prepared.error,update::BranchActivationError::none);ASSERT_TRUE(prepared.permit);
    EXPECT_EQ(activation->check(*prepared.permit,window()),update::BranchActivationError::none);
    EXPECT_TRUE(h.status().source_maintenance);EXPECT_EQ(h.wait(h.save_async("forbidden during OTA",source,970)).outcome,OwnerOutcome::busy);
    permit->release_allowed.store(true);EXPECT_EQ(release().outcome,OwnerOutcome::saved);EXPECT_FALSE(h.status().source_maintenance);
    // LabActivationLease remains an explicit test fixture, not a production
    // provider. No assertion turns this native permit into a NOR/boot effect.
}
class MaintenanceTransport : public ActivationIpc {
protected:
    update::SourceMaintenanceClient* root_client{};
    void SetUp() override {
        activation_prepare=false;activation_source_hold=false;maintenance_transport=true;root_principal=true;ActivationIpc::SetUp();connect_root();
    }
    void connect_root(){
        root_client=source_reader.get();
    }
    void TearDown() override {root_client=nullptr;ActivationIpc::TearDown();}
    mc::Payload rpc(const mc::BranchRequest& q){
        const auto result=root_client->call(q,Clock::now()+2s);
        if(!result.value){throw std::runtime_error("maintenance actual RPC codec/transport "+std::to_string(static_cast<int>(result.error.value_or(ipc::CodecError::invalid_message))));}
        return result.value->payload;
    }
    mc::BranchReply observe(mc::BranchAction action=mc::BranchAction::query_maintenance){
        const auto until=Clock::now()+5s;
        while(Clock::now()<until){auto reply=rpc(command(action));if(const auto* record=std::get_if<mc::BranchReply>(&reply)){return *record;}
            const auto* error=std::get_if<mc::Error>(&reply);if(!error||error->code!=ipc::ErrorCode::busy){throw std::runtime_error("maintenance actual RPC refused");}
            std::this_thread::sleep_for(2ms);
        }throw std::runtime_error("maintenance actual RPC pending");
    }
};
TEST_F(MaintenanceTransport, ActualWireHoldPrepareRootPublicationAndReleaseKeepSourceStable) {
    permit->hold_allowed.store(true);permit->release_allowed.store(true);const auto source=h.version();
    ASSERT_TRUE(std::holds_alternative<mc::BranchReply>(rpc(command(mc::BranchAction::hold_source))));
    const auto held=observe();ASSERT_TRUE(held.maintenance);EXPECT_TRUE(held.maintenance->source_verified);EXPECT_EQ(held.maintenance->active,wire_version(source));
    ASSERT_TRUE(std::holds_alternative<mc::BranchReply>(rpc(command())));const auto prepared=observe(mc::BranchAction::query);
    ASSERT_TRUE(prepared.record);EXPECT_TRUE(prepared.record->verified);
    const auto activated=activation->prepare(binding(),window());ASSERT_EQ(activated.error,update::BranchActivationError::none);ASSERT_TRUE(activated.permit);
    EXPECT_EQ(activation->check(*activated.permit,window()),update::BranchActivationError::none);EXPECT_TRUE(h.status().source_maintenance);
    ASSERT_TRUE(std::holds_alternative<mc::BranchReply>(rpc(command(mc::BranchAction::release_source))));
    const auto released=observe();ASSERT_TRUE(released.maintenance);ASSERT_TRUE(released.maintenance->release);EXPECT_FALSE(released.maintenance->source_verified);
    EXPECT_FALSE(h.status().source_maintenance);EXPECT_EQ(h.version(),source);
    EXPECT_FALSE(activated.permit->valid());
}
TEST_F(MaintenanceTransport, PreparedTargetAndLiveRootLeaseCannotReplaceMissingActualHold) {
    ASSERT_TRUE(std::holds_alternative<mc::BranchReply>(rpc(command())));ASSERT_TRUE(observe(mc::BranchAction::query).record->verified);
    EXPECT_TRUE(live->valid());EXPECT_FALSE(h.status().source_maintenance);
    const auto rejected=activation->prepare(binding(),window());EXPECT_NE(rejected.error,update::BranchActivationError::none);EXPECT_FALSE(rejected.permit);
    const auto metadata=publisher->inspect();ASSERT_TRUE(metadata.context);EXPECT_EQ(metadata.context->revision,1U);
}
TEST_F(MaintenanceTransport, SocketAndOwnerRestartPreserveHoldAndRenewProducer) {
    permit->hold_allowed.store(true);ASSERT_TRUE(std::holds_alternative<mc::BranchReply>(rpc(command(mc::BranchAction::hold_source))));const auto held=observe();
    root_client->stop();root_client=nullptr;restart_transport();connect_root();
    const auto reconnected=observe();ASSERT_TRUE(reconnected.maintenance);EXPECT_EQ(reconnected.maintenance,held.maintenance);
    restart_exported();const auto rebooted=observe();ASSERT_TRUE(rebooted.maintenance);EXPECT_EQ(rebooted.maintenance,held.maintenance);
    EXPECT_NE(rebooted.producer,held.producer);EXPECT_TRUE(rebooted.maintenance->source_verified);
    EXPECT_TRUE(h.status().source_maintenance);EXPECT_EQ(factory->creates.load(),0U);
}
TEST_F(MaintenanceTransport, WireAuthenticationCannotGrantNativeWriterOrBypassRevokedRpcMapping) {
    expect_error(rpc(command(mc::BranchAction::hold_source)),ipc::ErrorCode::forbidden);
    EXPECT_FALSE(std::filesystem::exists(registry_root.path/"registry.json"));permit->hold_allowed.store(true);
    ASSERT_TRUE(std::holds_alternative<mc::BranchReply>(rpc(command(mc::BranchAction::hold_source))));ASSERT_TRUE(observe().maintenance);
    allow_rpc.store(false);expect_error(rpc(command(mc::BranchAction::query_maintenance)),ipc::ErrorCode::forbidden);
    EXPECT_TRUE(h.status().source_maintenance);allow_rpc.store(true);EXPECT_TRUE(observe().maintenance->source_verified);
}
TEST_F(MaintenanceTransport, ActualSourceVersionMismatchCannotBeReportedAsVerifiedFromLedger) {
    permit->hold_allowed.store(true);ASSERT_TRUE(std::holds_alternative<mc::BranchReply>(rpc(command(mc::BranchAction::hold_source))));ASSERT_TRUE(observe().maintenance->source_verified);
    exported.store({});h.stop();
    {
        FileConfigStore external(file_test::files(h.root));ASSERT_EQ(external.open("local").outcome,StoreOutcome::loaded);
        h.site["display_name"]="external source change";const auto desired=h.validated_candidate();
        ASSERT_EQ(external.commit_audited(desired,external.current()->version,file_test::identifier(1101),
            {file_test::identifier(10),ChangeSource::local_cli,file_test::identifier(11101)}).outcome,StoreOutcome::saved);
    }
    h.start();exported.store(h.owner);const auto actual=observe();ASSERT_TRUE(actual.maintenance);
    EXPECT_FALSE(actual.maintenance->source_verified);EXPECT_NE(actual.maintenance->expected,actual.maintenance->active);
    EXPECT_EQ(actual.maintenance->active,wire_version(h.version()));EXPECT_TRUE(h.status().source_maintenance);
}
TEST_F(BranchHeldStartup, ChildReleaseThroughActualSocketUsesChildVersionAndKeepsParentNamespace) {
    run_owner(open());const auto child=h.version();permit->release_allowed.store(true);
    file_test::TempRoot endpoint,keys;struct Mask {mode_t previous{::umask(0177)};~Mask(){::umask(previous);}} mask;
    ipc::create_lab_keypair(keys.path,"server");ipc::create_lab_keypair(keys.path,"root");
    auto handler=make_config_branch_ipc_adapter({[this]{return h.owner;},[](auto principal,OwnerAction)->std::optional<AuthContext>{return principal=="root"?std::optional{admin()}:std::nullopt;}});
    mc::ServerOptions options;options.directory=endpoint.path;options.secret_key=keys.path/"server.secret";options.handler=handler;
    options.peers={{keys.path/"root.public","root",static_cast<unsigned>(mc::Role::source_maintenance_operator)}};
    options.enable_config_branches=true;options.enable_source_maintenance=true;options.resource_profile=ipc::ResourceProfile::low_memory_256_mib;
    mc::Server server(options);server.start();mc::ClientOptions settings;settings.directory=endpoint.path;
    settings.secret_key=keys.path/"root.secret";settings.public_key=keys.path/"root.public";settings.server_key=keys.path/"server.public";
    settings.offer_config_branches=true;settings.offer_source_maintenance=true;settings.required_features={std::string(mc::source_maintenance_v1)};
    mc::Client client(settings);const auto canonical=*encode_config_branch_plan(plan);
    mc::BranchRequest release{mc::BranchAction::release_source,wire_id(32),wire_id(10032),canonical,wire_hash(canonical),0,wire_version(child)};
    const auto admitted=client.call(release,Clock::now()+2s);ASSERT_TRUE(admitted.value);ASSERT_TRUE(std::holds_alternative<mc::BranchReply>(admitted.value->payload));
    const mc::BranchRequest query{mc::BranchAction::query_maintenance,wire_id(30),{},{},wire_hash(canonical)};
    std::optional<mc::BranchReply> observed;const auto until=Clock::now()+4s;
    while(!observed&&Clock::now()<until){const auto result=client.call(query,Clock::now()+2s);ASSERT_TRUE(result.value);
        if(const auto* value=std::get_if<mc::BranchReply>(&result.value->payload)){observed=*value;break;}
        const auto* error=std::get_if<mc::Error>(&result.value->payload);ASSERT_TRUE(error);ASSERT_EQ(error->code,ipc::ErrorCode::busy);std::this_thread::sleep_for(2ms);
    }
    ASSERT_TRUE(observed);ASSERT_TRUE(observed->maintenance);ASSERT_TRUE(observed->maintenance->release);
    EXPECT_EQ(observed->maintenance->active,wire_version(child));EXPECT_EQ(observed->maintenance->active_branch,wire_uuid(plan.target_branch_id));
    EXPECT_EQ(observed->maintenance->source_branch,wire_uuid(plan.source_branch_id));EXPECT_FALSE(observed->maintenance->source_verified);EXPECT_EQ(h.version(),child);
}
} // namespace
