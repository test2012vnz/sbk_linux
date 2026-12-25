#pragma once

#include "rauc_config_registry_retention.hpp"
#include <sbk_edge/manager/config_branch_files.hpp>
#include <sbk_edge/manager/linux/config_branch_bootstrap.hpp>
#include <sys/prctl.h>

namespace sbk::edge::rauc_config_branch_abandonment {
using namespace boot_effect_lab;
using rauc_config_registry_retention::RegistryPin;
using rauc_config_registry_retention::StartupRegistry;

// Fork from the LAB's serial Root actor. Only the Manager worker opens the
// writable Manager roots. The parent keeps Root's exclusive leases and never
// sends a record, path or user-supplied payload across the socket.
class ManagerWorker final {
public:
    [[nodiscard]] static storage::ConfigBranchRegistryResult apply(const StartupRegistry& settings,
        const storage::ConfigBranchSlotSelection& active,std::string_view registry_sha256,
        const storage::BranchAbandonmentPermit& permit,const update::UpdateWindow& window,std::string_view nor_preimage) {
        return apply_with_boot_check(settings,active,registry_sha256,permit,window,[&] {return environment()==nor_preimage;});
    }

    [[nodiscard]] static storage::ConfigBranchRegistryResult apply_with_boot_check(const StartupRegistry& settings,
        const storage::ConfigBranchSlotSelection& active,std::string_view registry_sha256,
        const storage::BranchAbandonmentPermit& permit,const update::UpdateWindow& window,
        const std::function<bool()>& same_boot) {
        using storage::StoreOutcome;
        const auto operation=permit.operation();
        try {
            need(::getuid()==0&&::getgid()==0&&settings.owner&&settings.group&&settings.input&&
                settings.input->check(window)==platform::linux::ReleaseFilesError::none&&live(operation),"B8 Manager worker scope");
            int descriptors[2];
            need(!::socketpair(AF_UNIX,SOCK_SEQPACKET|SOCK_CLOEXEC|SOCK_NONBLOCK,0,descriptors),"B8 Manager worker channel");
            Fd parent_channel(descriptors[0]),worker_channel(descriptors[1]);
            const int credentials=1;
            for (const auto descriptor:descriptors) {
                need(!::setsockopt(descriptor,SOL_SOCKET,SO_PASSCRED,&credentials,sizeof(credentials)),"B8 Manager worker credentials");
            }
            const auto parent=::getpid();
            Child child;
            child.pid=::fork();
            need(child.pid>=0,"B8 Manager worker fork");
            if(child.pid==0){
                parent_channel.reset();
                child_main(worker_channel.get(),parent,settings,active,registry_sha256,permit);
            }
            worker_channel.reset();
            constexpr unsigned max_authorizations=12000;
            for(unsigned request=0;request<max_authorizations;++request){
                const auto frame=receive(parent_channel.get(),child.pid,settings.owner,settings.group,operation);
                if(frame==Frame::committed){
                    need(child.join(operation.deadline)==0&&live(operation)&&same_boot(),"B8 Manager worker terminal");
                    RegistryPin actual(settings.registry,settings.owner,window);
                    need(!actual.staged_entries()&&settings.input->check(window)==platform::linux::ReleaseFilesError::none&&
                        live(operation),"B8 Manager worker committed bytes");
                    return {StoreOutcome::loaded,{},std::make_shared<const storage::ConfigBranchRegistryState>(actual.state())};
                }
                need(frame==Frame::authorize&&live(operation)&&same_boot()&&live(operation),"B8 Manager worker admission");
                need(send(parent_channel.get(),Frame::permitted),"B8 Manager worker reply");
            }
        } catch (...) {
            if(!live(operation)){return {StoreOutcome::cancelled};}
        }
        return {StoreOutcome::recovery_required};
    }

private:
    friend struct ManagerWorkerChannelTestAccess;
    enum class Frame : unsigned char { authorize=1, permitted=2, committed=3 };
    struct WorkerAdmission { pid_t parent; storage::FileOperation operation; };
    static bool live(const storage::FileOperation& op) noexcept {
        const auto before=[&]{return !op.stop.stop_requested()&&std::chrono::steady_clock::now()<op.deadline;};
        return before()&&(!op.admitted||op.admitted(op.admission_context))&&before();
    }
    static bool send(int channel,Frame frame) noexcept {
        return ::send(channel,&frame,sizeof(frame),MSG_DONTWAIT|MSG_NOSIGNAL)==sizeof(frame);
    }
    static Frame receive(int channel,pid_t pid,uid_t uid,gid_t gid,const storage::FileOperation& op) {
        while(live(op)){
            pollfd poll{channel,POLLIN,0};
            const auto ready=::poll(&poll,1,5);
            if(ready==0||(ready<0&&errno==EINTR)){continue;}
            need(ready==1&&(poll.revents&POLLIN)&&live(op),"B8 Manager worker disconnected");
            alignas(cmsghdr) std::array<char,CMSG_SPACE(sizeof(ucred))> control{};
            Frame value{};
            iovec buffer{&value,sizeof(value)};
            msghdr message{};
            message.msg_iov=&buffer;message.msg_iovlen=1;
            message.msg_control=control.data();message.msg_controllen=control.size();
            need(::recvmsg(channel,&message,MSG_CMSG_CLOEXEC|MSG_DONTWAIT)==sizeof(value)&&!(message.msg_flags&(MSG_TRUNC|MSG_CTRUNC)),
                "B8 Manager worker frame");
            const auto* header=CMSG_FIRSTHDR(&message);
            need(header&&header->cmsg_level==SOL_SOCKET&&header->cmsg_type==SCM_CREDENTIALS&&header->cmsg_len==CMSG_LEN(sizeof(ucred)),
                "B8 Manager worker credential frame");
            ucred peer{};std::memcpy(&peer,CMSG_DATA(header),sizeof(peer));
            need(peer.pid==pid&&peer.uid==uid&&peer.gid==gid&&live(op),"B8 Manager worker peer");
            return value;
        }
        throw std::runtime_error("B8 Manager worker deadline");
    }
    [[noreturn]] static void child_main(int channel,pid_t parent,const StartupRegistry& settings,
        const storage::ConfigBranchSlotSelection& active,std::string_view registry_sha256,const storage::BranchAbandonmentPermit& inherited) {
        try {
            need(!::prctl(PR_SET_PDEATHSIG,SIGKILL,0,0,0)&&::getppid()==parent,"B8 Manager worker lost parent");
            need(channel==3||::dup2(channel,3)==3,"B8 Manager worker channel handoff");
            need(!::syscall(SYS_close_range,4U,~0U,0U),"B8 Manager worker close Root files");
            need(manager::linux::drop_config_branch_privileges(settings.owner,settings.group),"B8 Manager worker identity");
            need(!::prctl(PR_SET_PDEATHSIG,SIGKILL,0,0,0)&&::getppid()==parent,"B8 Manager worker lost parent after drop");
            const WorkerAdmission admission{parent,{inherited.operation().deadline,{}}};
            const storage::FileOperation guarded{admission.operation.deadline,{},[](const void* value) noexcept {
                const auto& gate=*static_cast<const WorkerAdmission*>(value);
                try {
                    return ::getppid()==gate.parent&&live(gate.operation)&&send(3,Frame::authorize)&&
                        receive(3,gate.parent,0,0,gate.operation)==Frame::permitted;
                } catch (...) { return false; }
            },&admission};
            const storage::BranchAbandonmentPermit crossing(inherited.record(),inherited.selection(),inherited.index(),guarded);
            auto registry=platform::linux::open_existing_durable_files(settings.registry);
            auto branches=platform::linux::open_existing_durable_files(settings.branches);
            need(registry.ok()&&branches.ok(),"B8 Manager worker storage");
            const auto raw=registry.files->read("registry.json",storage::config_branch_registry_max_bytes);
            need(raw.ok()&&boot_effect_record::sha(raw.bytes)==registry_sha256,"B8 Manager worker registry preimage");
            const auto bootstrap=storage::ConfigBranchRegistryState{inherited.record().identity.registry,active.reset_epoch,
                active.branch_id,active.initial_version,1,{}, {},active.reset_generation};
            manager::ConfigBranchPrepare owner(std::make_unique<storage::ConfigBranchRegistry>(std::move(registry.files)),
                manager::make_config_branch_directory_factory(std::move(branches.files)),bootstrap,storage::StoreLimits{});
            const auto result=owner.apply_abandonment(crossing);
            need(result.state&&(result.outcome==storage::StoreOutcome::loaded||result.outcome==storage::StoreOutcome::saved)&&
                live(guarded)&&send(3,Frame::committed),"B8 Manager worker commit");
            ::_exit(0);
        } catch (...) { ::_exit(92); }
    }
};
} // namespace sbk::edge::rauc_config_branch_abandonment
