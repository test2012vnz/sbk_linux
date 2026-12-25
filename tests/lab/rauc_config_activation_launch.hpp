#pragma once

#include "rauc_activation_guard.hpp"
#include "rauc_config_branch_writer.hpp"

namespace sbk::edge::rauc_config_activation {
using namespace boot_effect_lab;
namespace launch = rauc_config_branch_writer;
namespace development = update::development;

inline int run(std::string_view filename) {
    using development::root_branch_number;
    using development::root_branch_path;
    need(!::getuid() && !::getgid() && !::geteuid() && !::getegid(), "config activation Root identity");
    const auto mount_namespace = rauc_config_slot_mount::enter_for_policy(filename);
    Clock clock;
    const auto start = clock.now();
    need(start.has_value(), "config activation policy clock");
    const update::UpdateWindow operation{clock, *start, start->monotonic_ms + 30000, 5, {}};
    const auto deadline = launch::SteadyClock::now() + 30s;
    const auto policy = launch::pin_policy(root_branch_path(Json(filename)), operation);
    const auto config = launch::read_policy(policy->bytes(), "sbk.edge.rauc-config-activation",
        {"format", "version", "scope", "broker", "installed_trust", "metadata", "records", "manager"}, "install_intent_path");
    const auto& channel = config.at("broker");
    const auto peer = launch::manager_peer(channel);
    auto fd = launch::broker_socket(root_branch_number<int>(channel.at("descriptor")));
    const auto& scope = config.at("scope");
    install::record::exact(scope, {"plan_path", "actor_id", "trace_id", "registry_revision"});
    auto plan = development::read_root_branch_plan(scope.at("plan_path"), operation);
    const auto actor = scope.at("actor_id").get<std::string>();
    const auto trace = scope.at("trace_id").get<std::string>();
    const auto registry_revision = root_branch_number<std::uint64_t>(scope.at("registry_revision"));
    need(registry_revision > 1 && install::record::hex(actor, 32) && install::record::hex(trace, 32), "config activation hold lineage");

    const auto trust = development::load_installed_bootstrap(root_branch_path(config.at("installed_trust")), operation);
    need(trust.bootstrap != nullptr, "config activation installed trust");
    const auto& archives = trust.bootstrap->settings();
    std::optional<launch::AuthenticatedInstalledArchives> authenticated;
    if(!archives.slots){
        authenticated=launch::authenticate_installed_archives(*trust.bootstrap,nullptr,{},operation);
        need(hs(authenticated->fallback->document().sha256())==plan.plan.target_release_sha256,"config activation signed candidate");
    }
    const auto expected_intent = config.contains("install_intent_path") ?
        launch::pin_policy(root_branch_path(config.at("install_intent_path")), operation) : nullptr;

    auto [prepared_options, source_options] = launch::manager_readers(config.at("manager"));
    update::PreparedBranchClient prepared(std::move(prepared_options));
    update::SourceMaintenanceClient source(std::move(source_options));
    const auto nor = load_policy("/etc/sbk-boot-source.json");

    std::cout << Json{{"event", "config_branch_activation_ready"}, {"production_admission", false}}.dump() << '\n' << std::flush;
    if(channel.contains("preflight_ready")){
        need(update::accept_root_job_preflight(fd.get(),peer,deadline,operation.stop)==update::RootJobBrokerError::none,
            "config activation Manager bootstrap preflight");
    }else{launch::wait_manager(fd.get(), operation);}
    Fd directory(::open("/state/nor-guard", O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    need(directory.get() >= 0, "config activation journal directory");
    const auto owner = owner_lease(directory.get(), true);
    auto job = launch::reopen_job(config, nor, plan.plan, operation, deadline);
    const auto checkpoint = launch::open_job_checkpoint(job.checkpoint_root,*job.publisher,operation,
        {deadline,operation.stop},job.reservation->id());
    const auto history=rauc_journal_slots::Retained::open(*job.records,job.session->request().scope.reservation_id,
        directory.get(),owner.get(),{deadline,operation.stop},0,0,checkpoint,job.retained_health_windows);
    auto publication = rauc_journal_slots::Publisher::open_installed(job.session, directory.get(), owner.get(),
        {deadline, operation.stop},0,0,history);
    const journal::Journal ledger(directory.get(), owner.get(), journal::DisarmPolicy::required, 0, 0, {}, journal::FallbackPolicy::supported, publication);
    const auto installed = ledger.latest();
    need(installed && installed->intent.job == plan.plan.job_id && installed->intent.release_sha256 == plan.plan.target_release_sha256 &&
         installed->receipt && !installed->receipt->recovered &&
         installed->receipt->outcome == install::Readback::installed, "config activation installed journal");
    std::unique_ptr<rauc_config_slot_mount::View> inactive;
    if(!authenticated){
        const auto& request=job.reservation->request();
        const auto& candidate=request.target;
        need(candidate.install_generation==installed->intent.generation&&candidate.job_id==installed->intent.job&&
            candidate.install_operation_id==installed->intent.job&&candidate.release_sha256==installed->intent.release_sha256&&
            launch::bootname(nor,candidate.slot)==install::slot_name(installed->intent.target),"config activation installed slot binding");
        const auto boot=native::capture_linux_nor_boot(nor,operation);
        need(boot.boot&&boot.boot->facts().current_slot==request.source_slot,"config activation native running slot");
        inactive = rauc_config_slot_mount::open(archives, nor, *boot.boot, operation, mount_namespace.get());
        const storage::ConfigInstalledSlot target{candidate.slot,candidate.release_sha256,candidate.install_generation,
            candidate.install_operation_id,candidate.job_id};
        const storage::FileOperation work{deadline,operation.stop};
        const auto metadata=job.publisher->inspect(work,update::RootMetadataRead::read_only);
        authenticated=launch::authenticate_installed_archives(*trust.bootstrap,metadata.context.get(),request.source_slot,operation,&target);
    }
    need(installed->intent.bundle_sha256==hs(authenticated->fallback->artifact()->identity().sha256)&&
        installed->intent.release_sha256==hs(authenticated->fallback->document().sha256()),"config activation signed receipt identity");
    const auto checked = [&](const auto& pinned) { return pinned->check(operation) == native::ReleaseFilesError::none; };
    need(checked(policy) && checked(plan.input) && checked(trust.bootstrap) &&
        (!expected_intent || (checked(expected_intent) && expected_intent->bytes() == installed->bytes)), "config activation protected inputs changed");

    const auto acquire_broker=[&] {
      if(channel.contains("preflight_ready")){
        // Root's exact read-only queries are available after Manager bootstrap.
        // Negotiate them before the short broker/file proof clocks begin.
        const auto warmed_target=prepared.capture(plan.plan,launch::SteadyClock::now()+2s);
        const auto warmed_source=source.capture(plan.plan,launch::SteadyClock::now()+2s);
        need(warmed_target.observation&&warmed_source.observation,"config activation Manager preflight proofs");
        need(update::complete_root_job_preflight(fd.get(),peer,deadline,operation.stop)==update::RootJobBrokerError::none,
            "config activation Manager preflight completion");
      }
      const auto lease = update::issue_root_job_lease(fd.get(), peer, *job.publisher, job.reservation, job.session,
        std::min(deadline, launch::SteadyClock::now() + 4s), operation.stop);
      need(lease.lease != nullptr, "config activation authenticated Root resource lease");
      fd.reset();
      return lease.lease;
    };
    const Inputs inputs{*job.publisher, prepared, source, plan.plan, actor, trace, registry_revision,
        std::move(authenticated->current_files),std::move(authenticated->fallback_files),
        std::move(authenticated->current),std::move(authenticated->fallback)};
    rauc_activation_guard::ConfigGateOptions options;
    options.required = true;
    options.native = &inputs;
    options.publication = std::move(publication);
    if(channel.contains("preflight_ready")){options.acquire_broker=acquire_broker;}
    else{options.broker=acquire_broker();}
    rauc_activation_guard::activate(directory.get(), owner.get(), nor, std::move(options));
    return 0;
}
} // namespace sbk::edge::rauc_config_activation
