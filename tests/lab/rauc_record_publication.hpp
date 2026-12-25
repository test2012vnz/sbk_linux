#pragma once

#include <sbk_edge/platform/durable_files.hpp>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <stop_token>
#include <functional>
#include <map>
#include <memory>
#include <algorithm>
#include <cerrno>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>
#include <sys/stat.h>
#include <fcntl.h>

namespace sbk::edge::rauc_journal_slots {class Publisher;}
namespace sbk::edge::rauc_health_capacity {class Bank;}
namespace sbk::edge::rauc_install_record {struct Intent;}
namespace sbk::edge::rauc_install_journal {enum class FallbackPolicy; class CheckpointBoundary; class HealthCheckpointBoundary;}
namespace sbk::edge::update {class RootJobRecordSession;}
namespace sbk::edge::rauc_record_publication {
enum class Step { created, written, file_synced, renamed, directory_synced };
using Cut=std::function<void(Step)>;
using CanReplace=std::function<bool(std::string_view)>;
using Records=std::map<std::string,std::string>;
// Borrowed from the reader pinned by a publisher for this serial observation.
struct CheckpointView {
    const rauc_install_journal::CheckpointBoundary& boundary;
    std::string_view sha256;
    std::uint32_t generation;
    unsigned version;
};
struct HealthCheckpointView {
    const rauc_install_journal::HealthCheckpointBoundary& boundary;
};
// Borrowed context for one call; adapters translate it at their own layer.
struct Work {
    std::chrono::steady_clock::time_point deadline{std::chrono::steady_clock::time_point::max()};
    std::stop_token stop;
    bool (*admitted)(const void*) noexcept{};
    const void* admission_context{};
};

// Concrete slot storage only; never a Parent/config effect permit. Only the
// native adapter can construct a resource. A serialized inventory cannot mint
// this handle; every operation rechecks its actual owner and session.
class Publisher;
class DispatchResource {
public:
    virtual ~DispatchResource()=default;
    DispatchResource(const DispatchResource&)=delete;
    DispatchResource& operator=(const DispatchResource&)=delete;
    virtual const platform::ReservedRecordIdentity& marker_inventory() const noexcept=0;
    virtual const platform::ReservedRecordIdentity& receipt_inventory() const noexcept=0;
    // Cached observations for diagnostics, not readiness/no-grant proofs.
    virtual bool published() const noexcept=0;
    virtual bool consumed() const noexcept=0;
    virtual void check(int directory,int lease,unsigned uid,unsigned gid,std::string_view intent,Work={}) const=0;
    // Use only immediately after this publisher's complete validated journal
    // snapshot, under the same serial owner. Checks ownership without another
    // full record capture; never substitutes for that snapshot or grants I/O.
    virtual void check_pinned_owner(const Publisher&,int directory,int lease,unsigned uid,unsigned gid,
        std::string_view intent,Work={}) const=0;
    virtual bool publish_marker(const Cut&,Work={}) const=0;
    virtual void finish(std::string_view receipt,const Cut&,Work={}) const=0;
private:
    friend class sbk::edge::rauc_journal_slots::Publisher;
    DispatchResource()=default;
};

// Borrowed for one move of an already written and synced Bank inode.
class HealthPlacement final {
public:
    HealthPlacement(const HealthPlacement&)=delete;
    HealthPlacement& operator=(const HealthPlacement&)=delete;
    const int directory,lease,file;
    const std::string_view source,target,bytes;
    const std::uint32_t generation;
private:
    friend class sbk::edge::rauc_health_capacity::Bank;
    HealthPlacement(int directory_fd,int lease_fd,int file_fd,std::string_view from,std::string_view to,
        std::string_view payload,std::uint32_t install_generation)
        :directory(directory_fd),lease(lease_fd),file(file_fd),source(from),target(to),bytes(payload),generation(install_generation){}
};

// Storage I/O only. A publisher is never boot/install/Parent-grant authority.
// One serial caller; the concrete resource and its owner outlive the journals.
class Publisher {
public:
    virtual ~Publisher()=default;
    virtual void check_owner(int directory,int lease,unsigned uid,unsigned gid) const=0;
    virtual void check_completion_capacity() const=0;
    virtual void check_health_completion_capacity(std::string_view) const { check_completion_capacity(); }
    // Opt-in immutable logical view. Failure must throw; never return absence
    // as a fallback from an unreadable mapped backend. No effect authority.
    virtual bool logical_storage() const noexcept { return false; }
    virtual bool logical_dispatch() const noexcept { return false; }
    virtual bool fixed_health_storage() const noexcept { return false; }
    virtual bool health_window_storage() const noexcept { return false; }
    virtual std::shared_ptr<update::RootJobRecordSession> activation_records() const { return {}; }
    virtual Records logical_records() const { return {}; }
    virtual std::optional<CheckpointView> committed_checkpoint() const { return {}; }
    virtual std::optional<HealthCheckpointView> committed_health_checkpoint() const { return {}; }
    virtual void check_fixed_health_install() const {}
    virtual void check_install_capacity(const rauc_install_record::Intent&,rauc_install_journal::FallbackPolicy,std::size_t) const {
        throw std::runtime_error("mapped install capacity unsupported");
    }
    virtual std::unique_ptr<DispatchResource> reserve_dispatch(const std::string&,bool,Work={}) {
        throw std::runtime_error("mapped dispatch resource unsupported");
    }
    virtual bool supports_health_placement() const noexcept { return false; }
    virtual void place_health_record(const HealthPlacement&,const Cut&) {
        throw std::runtime_error("mapped health placement unsupported");
    }
    // True means a record was published now; an existing record is not a grant.
    virtual bool publish(const std::string& target,const std::string& bytes,const CanReplace&,const Cut&)=0;
    virtual bool publish_health_plan(std::string_view operation,const std::string& target,const std::string& bytes,
            const CanReplace& replace,const Cut& cut) {
        check_health_completion_capacity(operation);
        return publish(target,bytes,replace,cut);
    }
};
inline std::optional<std::string> logical_read(const Publisher* publisher,int directory,const std::string& name) {
    if(!publisher||!publisher->logical_storage()){return {};}
    const auto records=publisher->logical_records();const auto found=records.find(name);
    if(found==records.end()){return {};}
    struct stat named{};
    if(!::fstatat(directory,name.c_str(),&named,AT_SYMLINK_NOFOLLOW)||errno!=ENOENT){
        throw std::runtime_error("duplicate logical/physical journal record");
    }
    return found->second;
}
inline std::vector<std::string> merge_names(std::vector<std::string> names,const Publisher* publisher,std::size_t maximum) {
    if(publisher&&publisher->logical_storage()){
        for(const auto& [name,bytes]:publisher->logical_records()){
            (void)bytes;
            if(names.size()>=maximum||std::find(names.begin(),names.end(),name)!=names.end()){
                throw std::runtime_error("logical journal quota or duplicate");
            }
            names.push_back(name);
        }
    }
    return names;
}
} // namespace sbk::edge::rauc_record_publication
