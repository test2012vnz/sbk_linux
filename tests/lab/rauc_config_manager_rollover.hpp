#pragma once

#include "rauc_config_registry_retention.hpp"
#include <sbk_edge/manager/config_branch_files.hpp>
#include <sbk_edge/manager/linux/config_branch_bootstrap.hpp>
#include <sys/prctl.h>

namespace sbk::edge::rauc_config_manager_rollover {
using namespace boot_effect_lab;

// The Root parent retains the boot, selection, checkpoint and global owner
// leases. Only the Manager UID opens either writable store in the worker.
inline void run(const rauc_config_registry_retention::StartupRegistry& settings,
        const storage::ConfigBranchSelectionDocument& selection,const storage::ConfigBranchSlotSelection& active,
        std::uint64_t expected_revision,std::string_view registry_sha256,std::string_view checkpoint_sha256,
        std::span<const std::string> retired,storage::FileOperation op) {
    const auto parent=::getpid();
    Child worker;
    worker.pid=::fork();
    need(worker.pid>=0,"COW Manager rollover worker fork");
    if (worker.pid==0) {
        try {
            need(!::prctl(PR_SET_PDEATHSIG,SIGKILL,0,0,0)&&::getppid()==parent,"COW Manager rollover parent");
            need(!::syscall(SYS_close_range,3U,~0U,0U),"COW Manager rollover remove inherited handles");
            need(manager::linux::drop_config_branch_privileges(settings.owner,settings.group),"COW Manager rollover identity");
            // Linux clears the parent-death signal on credential changes.
            need(!::prctl(PR_SET_PDEATHSIG,SIGKILL,0,0,0)&&::getppid()==parent,"COW Manager rollover parent after drop");
            auto registry=platform::linux::open_existing_durable_files(settings.registry);
            auto branches=platform::linux::open_existing_durable_files(settings.branches);
            need(registry.ok()&&registry.files&&branches.ok()&&branches.files,"COW Manager rollover protected roots");
            const auto raw=registry.files->read("registry.json",storage::config_branch_registry_max_bytes);
            need(raw.ok()&&boot_effect_record::sha(raw.bytes)==registry_sha256,"COW Manager rollover registry changed");
            const auto bootstrap=storage::ConfigBranchRegistryState{selection.selections().registry_id,active.reset_epoch,
                active.branch_id,active.initial_version,1,{}, {},active.reset_generation};
            manager::ConfigBranchPrepare owner(std::make_unique<storage::ConfigBranchRegistry>(std::move(registry.files)),
                manager::make_config_branch_directory_factory(std::move(branches.files)),bootstrap,storage::StoreLimits{});
            const auto result=owner.roll_over(expected_revision,selection,checkpoint_sha256,retired,op);
            need(result.state&&result.state->rollover&&result.state->rollover->pending.empty()&&
                (result.outcome==storage::StoreOutcome::saved||result.outcome==storage::StoreOutcome::loaded),
                "COW Manager rollover could not finish");
            ::_exit(0);
        } catch (...) { ::_exit(92); }
    }
    need(worker.join(op.deadline)==0,"COW Manager rollover worker failed");
}
} // namespace sbk::edge::rauc_config_manager_rollover
