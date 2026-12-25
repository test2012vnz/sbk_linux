#pragma once

#include "rauc_reader_source.hpp"
#include "rauc_config_branch_prepare_channel.hpp"
#include <dirent.h>

namespace sbk::edge::rauc_config_branch_writer {
// Serial Root owner of the pin. Manager remains the sole filesystem writer.
// Capture the job and directory preimage before dispatch; accept only the
// expected registry transition and a private target locked by that process.
class PreparedTarget final {
    using Fd=boot_effect_lab::Fd;
    using StoreOutcome=storage::StoreOutcome;
public:
    PreparedTarget(std::filesystem::path registry,std::filesystem::path branches,update::RootJobBrokerPeer peer,
        const update::RootBranchWriteScope& scope)
        :registry_path_(std::move(registry)),branches_path_(std::move(branches)),peer_(peer),
         branch_(scope.plan.target_branch_id),existing_(scope.action==update::RootBranchWrite::recover),
         registry_(directory(registry_path_)),branches_(directory(branches_path_)),
         registry_lock_(lock(registry_.get())),branches_lock_(lock(branches_.get())) {
        using boot_effect_lab::need;
        identity_=storage::branch_abandonment_identity(scope.registry_id,scope.plan);
        need(identity_&&branch_!=scope.active_branch_id&&scope.active_branch_id==scope.plan.source_branch_id&&
            scope.operation_id==scope.plan.operation_id&&scope.active_version==scope.plan.expected_source&&
            (existing_||scope.action==update::RootBranchWrite::prepare)&&
            node(registry_.get())!=node(branches_.get()),"B8 prepare scope");
        expected_=read_registry();
        const storage::ChangeContext context{scope.actor_id,storage::ChangeSource::service,scope.trace_id};
        need(expected_.registry_id==scope.registry_id&&expected_.revision==scope.registry_revision&&
            expected_.reset_epoch==scope.reset_epoch&&expected_.reset_generation==scope.reset_generation&&
            !expected_.barrier&&expected_.maintenance&&!expected_.maintenance->release&&
            storage::config_branch_maintenance_matches(*expected_.maintenance,scope.plan)&&
            expected_.maintenance->context==context,"B8 held registry preimage");
        const auto row=std::ranges::find(expected_.jobs,scope.plan.operation_id,[](const auto& job){return job.plan.operation_id;});
        absent(branch_+".retiring");
        if(existing_){
            need(row!=expected_.jobs.end()&&row->plan==scope.plan&&!row->prepared&&row->context==context&&
                storage::config_branch_job_eligible(expected_,*row),"B8 existing prepare receipt");
            old_target_=target_directory();
        }else{
            need(row==expected_.jobs.end()&&expected_.jobs.size()<storage::config_branch_job_limit&&
                expected_.revision<UINT64_MAX,"B8 new target must have no registry entry");
            absent(branch_);
            expected_.jobs.push_back({expected_.reset_epoch,scope.plan,context,{},expected_.reset_generation});
            ++expected_.revision;
        }
        expected_bytes_=storage::encode_config_branch_registry(expected_).value();
    }

    template<class VerifySources>
    bool exchange(int descriptor,storage::BranchAbandonmentIndex& index,storage::FileOperation work,VerifySources verify) const {
        using namespace manager::linux::branch_prepare_channel;
        try {
            const auto message=receive(descriptor,peer_,work);
            if(!message){return false;}
            const auto target=target_directory();
            const auto target_lock=lock(target.get());
            const storage::BranchAbandonmentTarget measured{node(branches_.get()),node(branches_lock_.get()),
                node(target.get()),node(target_lock.get())};
            if(*message!=frame(existing_?Kind::existing_target:Kind::new_target,measured)||
                (existing_&&node(old_target_.get())!=measured.root)||(!existing_&&!empty_target(target.get()))){return false;}
            const auto check=[&]{
                return live(work)&&verify()&&namespace_matches(measured)&&live(work);
            };
            if(!check()){return false;}
            const storage::FileOperation guarded{work.deadline,work.stop,[](const void* value) noexcept {
                try{return (*static_cast<const decltype(check)*>(value))();}catch(...){return false;}
            },&check};
            const auto result=index.record_target(expected_,*identity_,measured,guarded,
                existing_?storage::BranchAbandonmentTargetMode::check_committed:storage::BranchAbandonmentTargetMode::record_new);
            return (result==StoreOutcome::saved||result==StoreOutcome::loaded)&&check()&&send(descriptor,frame(Kind::durable,measured),work);
        }catch(...){return false;}
    }
private:
    static platform::FileNodeId node(int fd) {
        const auto info=root_reader_source::stat(fd);
        return {static_cast<std::uint64_t>(info.st_dev),static_cast<std::uint64_t>(info.st_ino)};
    }
    bool private_owner(const struct stat& info,mode_t permissions) const {
        return info.st_uid==peer_.uid&&info.st_gid==peer_.gid&&(info.st_mode&07777U)==permissions;
    }
    Fd directory(const std::filesystem::path& path) const {
        using boot_effect_lab::need;
        need(path.is_absolute()&&path!="/"&&path.lexically_normal()==path,"B8 prepare directory path");
        Fd current(::open("/",O_RDONLY|O_DIRECTORY|O_CLOEXEC));
        for(const auto& part:path.relative_path()){
            Fd next(::openat(current.get(),part.c_str(),O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW));
            const auto info=root_reader_source::stat(next.get());
            need((info.st_uid==0||info.st_uid==peer_.uid)&&
                (!(info.st_mode&0022U)||(info.st_uid==0&&(info.st_mode&S_ISVTX))),"B8 prepare directory ancestor");
            current=std::move(next);
        }
        need(private_owner(root_reader_source::stat(current.get()),0700),"B8 prepare private directory");
        return current;
    }
    Fd lock(int directory_fd) const {
        auto file=root_reader_source::open_file(directory_fd,"owner.lock");
        const auto info=root_reader_source::stat(file.get());
        boot_effect_lab::need(S_ISREG(info.st_mode)&&private_owner(info,0600)&&info.st_size==0&&info.st_nlink==1,
            "B8 prepare owner lock");
        return file;
    }
    static bool held(int fd) {
        if(::flock(fd,LOCK_EX|LOCK_NB)!=0){return errno==EWOULDBLOCK;}
        (void)::flock(fd,LOCK_UN);
        return false;
    }
    Fd target_directory() const {
        Fd fd(::openat(branches_.get(),branch_.c_str(),O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW));
        boot_effect_lab::need(private_owner(root_reader_source::stat(fd.get()),0700)&&
            root_reader_source::same_mount(branches_.get(),fd.get()),"B8 prepare target ownership");
        return fd;
    }
    void absent(const std::string& name) const {
        struct stat info{};
        boot_effect_lab::need(::fstatat(branches_.get(),name.c_str(),&info,AT_SYMLINK_NOFOLLOW)!=0&&errno==ENOENT,
            "B8 prepare pre-existing target");
    }
    std::string read_registry_bytes() const {
        using boot_effect_lab::need;
        const auto fd=root_reader_source::open_file(registry_.get(),"registry.json");
        const auto before=root_reader_source::stat(fd.get());
        need(S_ISREG(before.st_mode)&&private_owner(before,0600)&&before.st_nlink==1&&before.st_size>0&&
            static_cast<std::uint64_t>(before.st_size)<=storage::config_branch_registry_max_bytes,"B8 prepare registry file");
        std::string body(static_cast<std::size_t>(before.st_size),'\0');
        need(root_reader_source::read_at(fd.get(),0,{reinterpret_cast<unsigned char*>(body.data()),body.size()})&&
            root_reader_source::same(before,root_reader_source::stat(fd.get()))&&
            root_reader_source::same(before,root_reader_source::stat(root_reader_source::open_file(registry_.get(),"registry.json").get())),
            "B8 prepare registry changed");
        return body;
    }
    storage::ConfigBranchRegistryState read_registry() const {
        boot_effect_lab::need(held(registry_lock_.get())&&held(branches_lock_.get()),"B8 Manager locks not held");
        return storage::decode_config_branch_registry(read_registry_bytes()).value();
    }
    static bool empty_target(int target_fd) {
        Fd copy(::openat(target_fd,".",O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW));
        DIR* scan=copy.get()>=0?::fdopendir(copy.get()):nullptr;
        if(!scan){return false;}
        (void)copy.release();
        const auto cleanup=[](DIR* stream){(void)::closedir(stream);};
        const std::unique_ptr<DIR,decltype(cleanup)> entries(scan,cleanup);
        while(true){
            errno=0;
            const auto* next=::readdir(entries.get());
            if(!next){return errno==0;}
            const std::string_view name(next->d_name);
            if(name!="."&&name!=".."&&name!="owner.lock"){return false;}
        }
    }
    bool namespace_matches(const storage::BranchAbandonmentTarget& pin) const {
        absent(branch_+".retiring");
        const auto registry=directory(registry_path_);
        const auto branches=directory(branches_path_);
        const auto target=target_directory();
        const auto target_lock=lock(target.get());
        return node(registry.get())==node(registry_.get())&&node(lock(registry.get()).get())==node(registry_lock_.get())&&
            node(branches.get())==pin.container&&node(lock(branches.get()).get())==pin.container_lock&&
            node(target.get())==pin.root&&node(target_lock.get())==pin.owner_lock&&
            held(registry_lock_.get())&&held(branches_lock_.get())&&held(target_lock.get())&&
            (existing_||empty_target(target.get()))&&read_registry_bytes()==expected_bytes_;
    }
    const std::filesystem::path registry_path_,branches_path_;
    const update::RootJobBrokerPeer peer_;
    const std::string branch_;
    const bool existing_;
    const Fd registry_,branches_,registry_lock_,branches_lock_;
    Fd old_target_;
    std::optional<storage::BranchAbandonmentIdentity> identity_;
    storage::ConfigBranchRegistryState expected_;
    std::string expected_bytes_;
};
}  // namespace sbk::edge::rauc_config_branch_writer
