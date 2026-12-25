#pragma once

#include "rauc_config_branch_writer.hpp"
#include <sbk_edge/storage/config_branch_registry.hpp>
#include <dirent.h>
#include <sys/file.h>

namespace sbk::edge::rauc_config_registry_retention {
using namespace boot_effect_lab;
namespace files=root_reader_source;
namespace launch=rauc_config_branch_writer;

struct RegistryBusy {};

inline bool branch_matches(const storage::ConfigBranchRegistryState& state,const storage::ConfigBranchSlotSelection& slot){
    if(slot.reset_epoch!=state.reset_epoch||slot.reset_generation!=state.reset_generation){return false;}
    if(!slot.prepared){
        return state.source_branch_id==slot.branch_id&&state.source.store_id==slot.initial_version.store_id&&
            state.source.binding_id==slot.initial_version.binding_id&&state.source.config_epoch==slot.initial_version.config_epoch;
    }
    const auto row=std::ranges::find_if(state.jobs,[&](const auto& job){return job.plan.operation_id==slot.prepared->operation_id;});
    if(row==state.jobs.end()||!row->prepared||row->reset_epoch!=state.reset_epoch||row->reset_generation!=state.reset_generation){return false;}
    const auto initial=storage::config_branch_target_version(row->plan,slot.initial_version.binding_id);
    return row->plan.job_id==slot.job_id&&row->plan.target_branch_id==slot.branch_id&&
        row->plan.target_release_sha256==slot.release_sha256&&row->prepared->plan_sha256==slot.prepared->plan_sha256&&
        initial==slot.initial_version&&std::ranges::find(row->prepared->versions,slot.initial_version)!=row->prepared->versions.end();
}

class RegistryPin final {
public:
    enum class Access { exclusive, observe };
    RegistryPin(std::filesystem::path path,uid_t owner,const update::UpdateWindow& window,Access access=Access::exclusive)
        :path_(std::move(path)),owner_(owner),root_(open_directory()),root_stamp_(files::stat(root_.get())),
         lock_(files::open_file(root_.get(),"owner.lock")),lock_stamp_(files::stat(lock_.get())) {
        need(window.live(),"retention registry deadline");
        need(protected_regular(lock_stamp_)&&lock_stamp_.st_size==0,"retention Manager owner lock");
        if(access==Access::exclusive&&::flock(lock_.get(),LOCK_EX|LOCK_NB)!=0){
            if(errno==EWOULDBLOCK){throw RegistryBusy{};}
            throw std::runtime_error("retention cannot lock Manager registry");
        }
        staged_=inspect_layout();
        registry_=files::open_file(root_.get(),"registry.json");
        registry_stamp_=files::stat(registry_.get());
        const auto raw=read_registry(registry_.get());
        state_=storage::decode_config_branch_registry(raw);
        need(state_.has_value(),"retention Manager registry document");
        digest_=boot_effect_record::sha(raw);
        check(window);
    }

    void check(const update::UpdateWindow& window) const {
        need(window.live(),"retention registry deadline");
        const auto directory=open_directory();
        const auto lock=files::open_file(directory.get(),"owner.lock");
        const auto registry=files::open_file(directory.get(),"registry.json");
        need(files::same(root_stamp_,files::stat(directory.get()))&&files::same(root_stamp_,files::stat(root_.get()))&&
             files::same(lock_stamp_,files::stat(lock.get()))&&files::same(lock_stamp_,files::stat(lock_.get()))&&
             files::same(registry_stamp_,files::stat(registry_.get()))&&inspect_layout()==staged_&&
             boot_effect_record::sha(read_registry(registry.get()))==digest_&&window.live(),
             "retention Manager registry changed");
    }

    const storage::ConfigBranchRegistryState& state() const {return *state_;}
    const std::string& sha256() const {return digest_;}
    std::size_t staged_entries() const {return staged_.general+staged_.rollover;}
    std::size_t staged_rollovers() const {return staged_.rollover;}

private:
    Fd open_directory() const {
        need(path_.is_absolute()&&path_!="/"&&path_.lexically_normal()==path_,"retention Manager registry path");
        Fd current(::open("/",O_RDONLY|O_DIRECTORY|O_CLOEXEC));
        for(const auto& part:path_.relative_path()){
            Fd next(::openat(current.get(),part.c_str(),O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC));
            const auto stamp=files::stat(next.get());
            const bool sticky_root=stamp.st_uid==0&&(stamp.st_mode&S_ISVTX);
            need((stamp.st_uid==0||stamp.st_uid==owner_)&&(!(stamp.st_mode&0022U)||sticky_root),
                 "retention Manager registry ancestor");
            current=std::move(next);
        }
        const auto stamp=files::stat(current.get());
        need(stamp.st_uid==owner_&&(stamp.st_mode&07777U)==0700,"retention private Manager registry");
        return current;
    }

    bool protected_regular(const struct stat& value) const {
        return S_ISREG(value.st_mode)&&value.st_uid==owner_&&value.st_nlink==1&&(value.st_mode&07777U)==0600;
    }

    std::string read_registry(int fd) const {
        const auto size=registry_stamp_.st_size;
        need(protected_regular(registry_stamp_)&&size>0&&static_cast<std::uint64_t>(size)<=storage::config_branch_registry_max_bytes&&
             files::same(registry_stamp_,files::stat(fd)),"retention Manager registry file identity");
        std::string body(static_cast<std::size_t>(size),'\0');
        need(files::read_at(fd,0,{reinterpret_cast<unsigned char*>(body.data()),body.size()})&&
             files::same(registry_stamp_,files::stat(fd)),"retention Manager registry readback");
        return body;
    }

    struct Staged {
        std::size_t general{},rollover{};
        bool operator==(const Staged&) const = default;
    };
    Staged inspect_layout() const {
        Fd fd(::openat(root_.get(),".",O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC));
        need(fd.get()>=0,"retention Manager registry scan");
        struct CloseDirectory {void operator()(DIR* directory) const {(void)::closedir(directory);}};
        const std::unique_ptr<DIR,CloseDirectory> entries(::fdopendir(fd.get()));
        need(bool(entries),"retention Manager registry scan descriptor");
        (void)fd.release();
        Staged staging;
        bool owner_lock{},registry{};
        while(true){
            errno=0;
            const auto* entry=::readdir(entries.get());
            if(!entry){need(errno==0,"retention Manager registry scan read");break;}
            const std::string_view name(entry->d_name);
            if(name=="."||name==".."){continue;}
            if(name=="owner.lock"){owner_lock=true;continue;}
            if(name=="registry.json"){registry=true;continue;}
            const bool general=name.size()==45&&name.starts_with("registry.")&&boot_effect_record::hex(name.substr(9,32),32);
            const bool rollover=name.size()==77&&name.starts_with("rollover.")&&boot_effect_record::hex(name.substr(9,64),64);
            need(name.ends_with(".tmp")&&(general||rollover),"retention Manager registry namespace");
            if(general){++staging.general;}else{++staging.rollover;}
            need(staging.general+staging.rollover<=8&&staging.rollover<=1,"retention Manager registry staging bounds");
            const auto temp=files::open_file(root_.get(),entry->d_name);
            const auto stamp=files::stat(temp.get());
            need(protected_regular(stamp)&&stamp.st_size>=0&&
                 static_cast<std::uint64_t>(stamp.st_size)<=storage::config_branch_registry_max_bytes,"retention Manager registry staging");
        }
        need(owner_lock&&registry,"retention Manager registry is missing");
        return staging;
    }

    const std::filesystem::path path_;
    const uid_t owner_;
    const Fd root_;
    const struct stat root_stamp_;
    const Fd lock_;
    const struct stat lock_stamp_;
    Staged staged_{};
    Fd registry_;
    struct stat registry_stamp_{};
    std::optional<storage::ConfigBranchRegistryState> state_;
    std::string digest_;
};

struct StartupRegistry {
    std::shared_ptr<const platform::linux::PinnedConfiguration> input;
    std::filesystem::path registry,branches;
    uid_t owner{};
    gid_t group{};
    std::optional<std::filesystem::path> abandonment_root{};
};

inline StartupRegistry startup_registry(const Json& filename,const Json& metadata,const update::UpdateWindow& window){
    auto input=launch::pin_policy(launch::development::root_branch_path(filename),window);
    const auto config=Json::parse(input->bytes());
    const auto& version=config.at("schema_version");
    const auto& settings=config.at("config_branches");
    need(version.is_number_integer()&&(version==1||version==2)&&settings.is_object()&&
         settings.size()==9+settings.count("abandonment_root")&&
         !config.contains("root_writer")&&!config.contains("root_activation")&&!config.contains("root_install")&&
         settings.at("install_context_root")==metadata.at("context_root")&&settings.at("selection_root")==metadata.at("selection_root"),
         "retention Manager startup scope");
    const auto owner=launch::development::root_branch_number<uid_t>(settings.at("uid"));
    const auto group=launch::development::root_branch_number<gid_t>(settings.at("gid"));
    need(owner>0&&owner!=static_cast<uid_t>(-1)&&group>0&&group!=static_cast<gid_t>(-1),"retention Manager startup identity");
    auto abandonment=settings.contains("abandonment_root")?
        std::optional{launch::development::root_branch_path(settings.at("abandonment_root"))}:std::nullopt;
    return {std::move(input),launch::development::root_branch_path(settings.at("registry_root")),
        launch::development::root_branch_path(settings.at("branches_root")),owner,group,std::move(abandonment)};
}
} // namespace sbk::edge::rauc_config_registry_retention
