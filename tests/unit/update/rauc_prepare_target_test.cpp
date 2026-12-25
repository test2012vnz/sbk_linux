#include "rauc_config_prepare_target.hpp"
#include "support/durable_test_support.hpp"

#include <sbk_edge/manager/config_branch_files.hpp>
#include <gtest/gtest.h>

namespace {
using namespace sbk::edge;
using namespace std::chrono_literals;
using boot_effect_lab::Child;
using boot_effect_lab::Fd;
using file_test::identifier;
using storage::StoreOutcome;
namespace wire=manager::linux::branch_prepare_channel;

class B8PrepareTarget : public ::testing::Test {
protected:
    enum class Cut { none, wrong_inode, replaced_target, before_ack, stopped, no_pin };
    file_test::TempRoot source,registry,branches,fence;
    storage::ChangeContext change{identifier(1),storage::ChangeSource::service,identifier(2)};
    storage::ConfigBranchRegistryState initial;
    storage::ConfigBranchForkPlan plan;
    std::uint64_t held_revision{};

    void SetUp() override {
        storage::FileConfigStore input(file_test::files(source.path));
        ASSERT_EQ(input.initialize_audited("local",identifier(3),identifier(4),{std::string(64,'a'),
            {{"site.json","lab.site","1","{\"value\":1}"}}},identifier(5),change).outcome,StoreOutcome::saved);
        const auto& active=*input.current();
        const auto inventory=input.inspect_storage(active.version);
        ASSERT_TRUE(inventory.inventory);
        initial={identifier(6),identifier(7),identifier(8),active.version,1,{},{}};
        plan={identifier(9),identifier(10),"manager.config","single-root-to-branches-v1",std::string(64,'b'),initial.source_branch_id,
            active.version,inventory.inventory->inventory_sha256,2,{},identifier(11),identifier(12),identifier(13),
            {{"local",1,active.version.generation_id,identifier(14),active.hardware_profile_digest,active.content_digest}}};
        storage::ConfigBranchRegistry owner(file_test::files(registry.path));
        ASSERT_EQ(owner.initialize(initial).outcome,StoreOutcome::saved);
        const auto held=owner.hold_source(initial.revision,plan,change);
        ASSERT_EQ(held.outcome,StoreOutcome::saved);
        held_revision=held.state->revision;
        ASSERT_TRUE(file_test::files(branches.path));
    }

    void run(Cut cut,bool recover=false){
        int endpoints[2];
        ASSERT_EQ(::socketpair(AF_UNIX,SOCK_SEQPACKET|SOCK_CLOEXEC|SOCK_NONBLOCK,0,endpoints),0);
        Fd root(endpoints[0]),manager_channel(endpoints[1]);
        const int enabled=1;
        for(const auto fd:endpoints){ASSERT_EQ(::setsockopt(fd,SOL_SOCKET,SO_PASSCRED,&enabled,sizeof(enabled)),0);}
        const storage::FileOperation work{std::chrono::steady_clock::now()+4s,{}};
        const update::RootJobBrokerPeer root_peer{::getpid(),::getuid(),::getgid()};
        const wire::Frame barrier=wire::frame(wire::Kind::durable,{});
        Child child;
        child.pid=::fork();
        ASSERT_GE(child.pid,0);
        if(child.pid==0){
            root.reset();
            try{
                storage::FileConfigStore input(file_test::files(source.path));
                if(input.open("local").outcome!=StoreOutcome::loaded){::_exit(91);}
                auto files=manager::make_config_branch_directory_factory(file_test::files(branches.path));
                manager::ConfigBranchPrepare owner(std::make_unique<storage::ConfigBranchRegistry>(file_test::files(registry.path)),
                    files,initial,storage::StoreLimits{},[&](const auto& pin,bool existing,auto live){
                        auto reported=pin;
                        if(cut==Cut::wrong_inode){++reported.root.inode;}
                        if(wire::send(manager_channel.get(),wire::frame(existing?wire::Kind::existing_target:wire::Kind::new_target,reported),live)&&
                            wire::receive(manager_channel.get(),root_peer,live)==wire::frame(wire::Kind::durable,pin)){
                            return StoreOutcome::saved;
                        }
                        return StoreOutcome::cancelled;
                    });
                if(!wire::send(manager_channel.get(),barrier,work)||wire::receive(manager_channel.get(),root_peer,work)!=barrier){::_exit(92);}
                const auto result=recover?owner.recover(input,plan,change,work):owner.prepare(input,plan,change,work);
                ::_exit(result.outcome==StoreOutcome::saved?0:result.outcome==StoreOutcome::cancelled?42:93);
            }catch(...){::_exit(94);}
        }
        manager_channel.reset();
        const update::RootJobBrokerPeer manager_peer{child.pid,::getuid(),::getgid()};
        ASSERT_EQ(wire::receive(root.get(),manager_peer,work),barrier);
        const auto action=recover?update::RootBranchWrite::recover:update::RootBranchWrite::prepare;
        const update::RootBranchWriteScope scope{action,plan,plan.operation_id,change.trace_id,change.actor_id,initial.registry_id,
            initial.reset_epoch,initial.source_branch_id,initial.reset_generation,held_revision+(recover?1U:0U),initial.source};
        const rauc_config_branch_writer::PreparedTarget permit(registry.path,branches.path,manager_peer,scope);
        storage::BranchAbandonmentIndex index(file_test::files(fence.path));
        ASSERT_TRUE(wire::send(root.get(),barrier,work));
        std::stop_source cancellation;
        if(cut==Cut::stopped){cancellation.request_stop();}
        bool replaced=false;
        const auto target=branches.path/plan.target_branch_id;
        const auto verified=[&]{
            if(cut==Cut::replaced_target&&!replaced){
                const auto original=branches.path/"original";
                std::filesystem::rename(target,original);
                std::filesystem::create_directory(target);
                (void)::chmod(target.c_str(),0700);
                file_test::put(target/"owner.lock","");
                replaced=true;
            }
            return cut!=Cut::before_ack||!std::filesystem::exists(fence.path/"index.json");
        };
        const bool acknowledged=permit.exchange(root.get(),index,{work.deadline,cancellation.get_token()},verified);
        EXPECT_EQ(acknowledged,cut==Cut::none);
        (void)::shutdown(root.get(),SHUT_WR);
        EXPECT_EQ(child.join(work.deadline),cut==Cut::none?0:42);
        const auto bytes=file_test::get(registry.path/"registry.json");
        const auto state=storage::decode_config_branch_registry(bytes);
        ASSERT_TRUE(state&&state->jobs.size()==1);
        EXPECT_EQ(state->jobs.front().prepared.has_value(),cut==Cut::none);
        EXPECT_EQ(std::filesystem::exists(target/"store.json"),cut==Cut::none);
        const auto sidecar=fence.path/"index.json";
        if(cut==Cut::none||cut==Cut::before_ack){
            const auto stored=nlohmann::json::parse(file_test::get(sidecar));
            struct stat info{};
            ASSERT_EQ(::stat(target.c_str(),&info),0);
            EXPECT_EQ(stored.at("rows").at(0).at("target").at(2).at(1),static_cast<std::uint64_t>(info.st_ino));
        }else{
            EXPECT_FALSE(std::filesystem::exists(sidecar));
        }
    }
};

TEST_F(B8PrepareTarget, ActualManagerCopiesOnlyAfterRootPinsItsDirectory){run(Cut::none);}
TEST_F(B8PrepareTarget, WrongInodeCannotBePinned){run(Cut::wrong_inode);}
TEST_F(B8PrepareTarget, ReplacedDirectoryCannotBePinned){run(Cut::replaced_target);}
TEST_F(B8PrepareTarget, StopBeforeRootCommitLeavesNoPin){run(Cut::stopped);}
TEST_F(B8PrepareTarget, AfterDurablePinBeforeAckCanRecoverOnlySameInode){
    run(Cut::before_ack);
    ASSERT_FALSE(::testing::Test::HasFatalFailure());
    run(Cut::none,true);
}
TEST_F(B8PrepareTarget, RecoveryCannotAdoptTargetWithoutDurablePin){
    run(Cut::wrong_inode);
    ASSERT_FALSE(::testing::Test::HasFatalFailure());
    run(Cut::no_pin,true);
}
}  // namespace
