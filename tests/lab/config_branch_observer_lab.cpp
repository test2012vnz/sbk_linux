#include <sbk_edge/update/config_branch_activation.hpp>
#include <sbk_edge/update/development/root_branch_policy.hpp>
#include <chrono>
#include <fstream>
#include <iostream>
#include <unistd.h>
#include <time.h>

namespace {
using namespace sbk::edge;
using Json=nlohmann::json;
using namespace std::chrono_literals;
void need(bool accepted,const char* message){if(!accepted){throw std::runtime_error(message);}}
class Clock final : public update::UpdateClock {
public:
    std::optional<update::ClockPair> now() const noexcept override {
        timespec mono{},boot{};
        if(::clock_gettime(CLOCK_MONOTONIC,&mono)||::clock_gettime(CLOCK_BOOTTIME,&boot)){return {};}
        return update::ClockPair{mono.tv_sec*1000+mono.tv_nsec/1'000'000,boot.tv_sec*1000+boot.tv_nsec/1'000'000};
    }
};
ipc::manager_config::ClientOptions manager_options(const Json& settings){
    using update::development::root_branch_path;
    ipc::manager_config::ClientOptions result;
    result.directory=root_branch_path(settings.at("directory"));
    result.secret_key=root_branch_path(settings.at("secret_key"));
    result.public_key=root_branch_path(settings.at("public_key"));
    result.server_key=root_branch_path(settings.at("server_key"));
    return result;
}
}

// Diagnostic reads only. No broker grant, registry command or slot effect.
int main(int argc,char** argv) {
    try {
        need(argc==2&&!::getuid()&&!::geteuid()&&!::getgid()&&!::getegid(),"branch observer Root arguments");
        std::ifstream marker("/etc/sbk-cow-rl09-lab");std::string line;
        need(static_cast<bool>(std::getline(marker,line))&&line=="factory-and-boot-v1","branch observer LAB marker");
        Clock clock;
        const auto now=clock.now();need(now.has_value(),"branch observer clock");
        const update::UpdateWindow operation{clock,*now,now->monotonic_ms+30000,5,{}};
        const auto path=update::development::root_branch_path(Json(argv[1]));
        const auto pinned=platform::linux::read_pinned_configuration({path.parent_path(),path.filename().string(),0},operation);
        const auto input=pinned.configuration;need(input!=nullptr,"branch observer protected policy");
        const auto policy=Json::parse(input->bytes());
        need(policy.is_object()&&policy.size()==4&&policy.at("format")=="sbk.edge.config-branch-observer"&&
            policy.at("version").is_number_unsigned()&&policy.at("version")==1,"branch observer policy");
        const auto plan=update::development::read_root_branch_plan(policy.at("plan_path"),operation);
        const auto& manager=policy.at("manager");
        need(manager.is_object()&&manager.size()==6,"branch observer reader policy");
        auto source_options=manager_options(manager);
        auto prepared_options=source_options;
        prepared_options.secret_key=update::development::root_branch_path(manager.at("prepared_secret_key"));
        prepared_options.public_key=update::development::root_branch_path(manager.at("prepared_public_key"));
        need(source_options.secret_key!=prepared_options.secret_key&&source_options.public_key!=prepared_options.public_key,
            "branch observer distinct readers");
        update::SourceMaintenanceClient source(std::move(source_options));
        update::PreparedBranchClient prepared(std::move(prepared_options));
        const auto held=source.capture(plan.plan,std::chrono::steady_clock::now()+2s);
        const auto target=prepared.capture(plan.plan,std::chrono::steady_clock::now()+2s);
        need(input->check(operation)==platform::linux::ReleaseFilesError::none&&
            plan.input->check(operation)==platform::linux::ReleaseFilesError::none,"branch observer inputs changed");
        std::cout<<Json{{"event","rl09_branch_observation"},{"source_error",static_cast<unsigned>(held.error)},
            {"source_stage",held.stage},{"source_verified",held.observation!=nullptr},
            {"registry_revision",held.observation?held.observation->reply().registry_revision:0},
            {"prepared_error",static_cast<unsigned>(target.error)},{"prepared_stage",target.stage},
            {"prepared_verified",target.observation!=nullptr},{"write_dispatched",false},
            {"production_admission",false}}.dump()<<'\n'<<std::flush;
        return 0;
    }catch(const std::exception& error){std::cerr<<"RL09 branch observer: "<<error.what()<<'\n';return 1;}
}
