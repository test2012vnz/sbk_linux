#include <sbk_edge/storage/config_branch_registry.hpp>
#include <sbk_edge/storage/config_reset.hpp>
#include <nlohmann/json.hpp>
#include <openssl/rand.h>
#include <openssl/evp.h>
#include <algorithm>
#include <array>
#include <charconv>
#include <limits>
#include <set>
#include <stdexcept>

namespace sbk::edge::storage {
namespace {
using J=nlohmann::json;
using platform::FileError;
struct Error { StoreOutcome outcome; FileError file{FileError::none}; };
void require(bool value) { if (!value) { throw Error{StoreOutcome::invalid_input}; } }
bool hex(std::string_view value,std::size_t size) {
    return value.size()==size && value.find_first_not_of('0')!=value.npos &&
        std::all_of(value.begin(),value.end(),[](char c){return(c>='0'&&c<='9')||(c>='a'&&c<='f');});
}
std::string digest(std::string_view bytes) {
    std::array<unsigned char,32> output{}; unsigned count=0;
    if (EVP_Digest(bytes.data(),bytes.size(),output.data(),&count,EVP_sha256(),nullptr)!=1 || count!=output.size()) { throw Error{StoreOutcome::io_failed}; }
    constexpr char digits[]="0123456789abcdef"; std::string out(64,'0');
    for (std::size_t i=0;i<output.size();++i) { out[2*i]=digits[output[i]>>4U];out[2*i+1]=digits[output[i]&15U]; } return out;
}
void io(platform::FileResult value) {
    if (!value.ok()) { throw Error{value.error==FileError::limit || value.error==FileError::no_space?StoreOutcome::capacity:
        value.error==FileError::unsupported?StoreOutcome::unsupported:StoreOutcome::io_failed,value.error}; }
}
void admitted(const FileOperation& op) {
    if (op.stop.stop_requested() || std::chrono::steady_clock::now()>=op.deadline ||
        (op.admitted && !op.admitted(op.admission_context)) || op.stop.stop_requested() || std::chrono::steady_clock::now()>=op.deadline) {
        throw Error{StoreOutcome::cancelled};
    }
}
void keys(const J& value,std::initializer_list<std::string_view> names) {
    require(value.is_object() && value.size()==names.size());
    for (auto name:names) { require(value.contains(std::string(name))); }
}
std::string text(const J& value,const char* name) { require(value.at(name).is_string()); return value.at(name).get<std::string>(); }
std::uint64_t number(const J& value,const char* name,std::uint64_t maximum) {
    const auto& field=value.at(name); require(field.is_number_unsigned() && field<=maximum); return field.get<std::uint64_t>();
}
std::uint64_t decimal(const J& value) {
    require(value.is_string()); const auto& raw=value.get_ref<const std::string&>();
    require(!raw.empty() && raw.size()<=20 && raw.front()!='0'); std::uint64_t result{};
    const auto parsed=std::from_chars(raw.data(),raw.data()+raw.size(),result);
    require(parsed.ec==std::errc{} && parsed.ptr==raw.data()+raw.size() && result); return result;
}
bool version(const ConfigVersion& value) {
    return hex(value.store_id,32)&&hex(value.config_epoch,32)&&hex(value.generation_id,32)&&value.revision &&
        !value.binding_id.empty()&&value.binding_id.size()<=64 &&
        ((value.binding_id.front()>='a'&&value.binding_id.front()<='z')||(value.binding_id.front()>='0'&&value.binding_id.front()<='9'))&&
        std::all_of(value.binding_id.begin(),value.binding_id.end(),[](char c){return(c>='a'&&c<='z')||(c>='0'&&c<='9')||c=='_'||c=='-';});
}
J encode(const ConfigVersion& value) {
    return {{"store_id",value.store_id},{"binding_id",value.binding_id},{"config_epoch",value.config_epoch},
        {"revision",std::to_string(value.revision)},{"generation_id",value.generation_id}};
}
ConfigVersion decode_version(const J& value) {
    keys(value,{"store_id","binding_id","config_epoch","revision","generation_id"});
    return {text(value,"store_id"),text(value,"binding_id"),text(value,"config_epoch"),decimal(value.at("revision")),text(value,"generation_id")};
}
constexpr std::array source_names{"local_cli","web","cloud","provisioner","service"};
J encode(const ChangeContext& value) {
    require(valid_change_context(value));
    return {{"actor_id",value.actor_id},{"source",source_names.at(static_cast<std::size_t>(value.source))},{"trace_id",value.trace_id}};
}
ChangeContext decode_context(const J& value) {
    keys(value,{"actor_id","source","trace_id"}); const auto name=text(value,"source");
    const auto found=std::find(source_names.begin(),source_names.end(),name); require(found!=source_names.end());
    return {text(value,"actor_id"),static_cast<ChangeSource>(found-source_names.begin()),text(value,"trace_id")};
}
bool limits_valid(const StoreLimits& value) {
    const StoreLimits hard;
    return value.document_bytes&&value.document_bytes<=hard.document_bytes&&value.generation_bytes&&value.generation_bytes<=hard.generation_bytes&&
        value.manifest_bytes&&value.manifest_bytes<=hard.manifest_bytes&&value.record_bytes&&value.record_bytes<=hard.record_bytes&&
        value.journal_bytes&&value.journal_bytes<=hard.journal_bytes&&value.retained_generations&&value.retained_generations<=file_config_max_generations&&
        value.operation_records&&value.operation_records<=hard.operation_records&&value.quota_bytes&&value.quota_bytes<=hard.quota_bytes&&
        value.free_space_floor_bytes<=hard.free_space_floor_bytes;
}
J encode(const StoreLimits& value) {
    return {{"document_bytes",value.document_bytes},{"generation_bytes",value.generation_bytes},{"manifest_bytes",value.manifest_bytes},
        {"record_bytes",value.record_bytes},{"journal_bytes",value.journal_bytes},{"retained_generations",value.retained_generations},
        {"operation_records",value.operation_records},{"quota_bytes",value.quota_bytes},{"free_space_floor_bytes",value.free_space_floor_bytes}};
}
StoreLimits decode_limits(const J& value) {
    keys(value,{"document_bytes","generation_bytes","manifest_bytes","record_bytes","journal_bytes","retained_generations",
        "operation_records","quota_bytes","free_space_floor_bytes"}); StoreLimits out;
    out.document_bytes=static_cast<std::size_t>(number(value,"document_bytes",out.document_bytes));
    out.generation_bytes=static_cast<std::size_t>(number(value,"generation_bytes",out.generation_bytes));
    out.manifest_bytes=static_cast<std::size_t>(number(value,"manifest_bytes",out.manifest_bytes));
    out.record_bytes=static_cast<std::size_t>(number(value,"record_bytes",out.record_bytes));
    out.journal_bytes=static_cast<std::size_t>(number(value,"journal_bytes",out.journal_bytes));
    out.retained_generations=static_cast<std::size_t>(number(value,"retained_generations",file_config_max_generations));
    out.operation_records=static_cast<std::size_t>(number(value,"operation_records",out.operation_records));
    out.quota_bytes=number(value,"quota_bytes",out.quota_bytes); out.free_space_floor_bytes=number(value,"free_space_floor_bytes",out.free_space_floor_bytes);
    return out;
}
bool valid_prepared(const ConfigBranchJob& job) {
    if (!job.prepared) { return true; }
    const auto& prepared=*job.prepared;
    const auto plan=encode_config_branch_plan(job.plan);
    if (!plan || prepared.plan_sha256!=digest(*plan)) { return false; }
    if (!hex(prepared.inventory_sha256,64)||!limits_valid(prepared.limits)||!prepared.reserved_bytes||prepared.reserved_bytes>prepared.limits.quota_bytes||
        prepared.versions.size()!=job.plan.bindings.size()||prepared.versions.size()>=prepared.limits.retained_generations) { return false; }
    std::set<std::string_view> seen;
    for (const auto& value:prepared.versions) {
        const auto expected=config_branch_target_version(job.plan,value.binding_id);
        if (!expected || value!=*expected || !seen.insert(value.binding_id).second) { return false; }
    }
    return true;
}
bool valid(const ConfigBranchRegistryState& value) {
    if (!hex(value.registry_id,32)||!hex(value.reset_epoch,32)||!hex(value.source_branch_id,32)||!version(value.source)||
        !value.revision||!value.reset_generation||value.jobs.size()>config_branch_job_limit||
        (value.format_version!=1&&value.format_version!=2)||(value.format_version==1&&value.maintenance)) { return false; }
    if (value.maintenance) {
        const auto& hold=*value.maintenance;
        if (!hex(hold.operation_id,32)||!hex(hold.job_id,32)||!hex(hold.plan_sha256,64)||!hex(hold.branch_id,32)||
            !version(hold.expected)||!valid_change_context(hold.context)||!hex(hold.reset_epoch,32)||
            !hold.reset_generation||hold.reset_generation>value.reset_generation||
            (hold.reset_generation==value.reset_generation&&hold.reset_epoch!=value.reset_epoch)) { return false; }
        if (hold.release) {
            if (!hex(hold.release->operation_id,32)||hold.release->operation_id==hold.operation_id||
                !valid_change_context(hold.release->context)||hold.release->context.actor_id!=hold.context.actor_id||
                hold.release->context.source!=hold.context.source) { return false; }
        } else if (value.barrier||hold.reset_epoch!=value.reset_epoch||hold.reset_generation!=value.reset_generation) { return false; }
    }
    if (value.barrier && (!hex(value.barrier->branch_id,32)||!hex(value.barrier->operation_id,32)||!version(value.barrier->expected)||!valid_change_context(value.barrier->context)||
        value.barrier->operation_id==value.reset_epoch)) { return false; }
    std::set<std::string_view> operations,branches,stores;
    for (const auto& job:value.jobs) {
        if (!hex(job.reset_epoch,32)||!job.reset_generation||job.reset_generation>value.reset_generation||!valid_config_branch_plan(job.plan)||!valid_change_context(job.context)||!valid_prepared(job)||
            !operations.insert(job.plan.operation_id).second||!branches.insert(job.plan.target_branch_id).second||!stores.insert(job.plan.target_store_id).second) { return false; }
        if (job.reset_generation==value.reset_generation && job.reset_epoch!=value.reset_epoch) { return false; }
    }
    struct Namespace { std::string_view branch,store,epoch; };
    std::vector<Namespace> reachable{{value.source_branch_id,value.source.store_id,value.source.config_epoch}};
    std::set<std::string_view> checked;
    for (std::size_t pass=0;pass<value.jobs.size();++pass) {
        for (const auto& job:value.jobs) {
            if (!config_branch_job_eligible(value,job) || checked.contains(job.plan.operation_id)) { continue; }
            if (!std::any_of(reachable.begin(),reachable.end(),[&](const auto& root){return root.branch==job.plan.source_branch_id&&
                root.store==job.plan.expected_source.store_id&&root.epoch==job.plan.expected_source.config_epoch;})) { continue; }
            if (std::any_of(reachable.begin(),reachable.end(),[&](const auto& root){return root.branch==job.plan.target_branch_id||root.store==job.plan.target_store_id;})) { return false; }
            checked.insert(job.plan.operation_id);
            if (job.prepared) { reachable.push_back({job.plan.target_branch_id,job.plan.target_store_id,job.plan.target_config_epoch}); }
        }
    }
    if (value.maintenance&&!value.maintenance->release) {
        const auto& hold=*value.maintenance;
        if (!std::any_of(reachable.begin(),reachable.end(),[&](const auto& root){return root.branch==hold.branch_id&&
            root.store==hold.expected.store_id&&root.epoch==hold.expected.config_epoch;})) { return false; }
        for (const auto& job:value.jobs) {
            if (job.plan.operation_id==hold.operation_id&&(!config_branch_maintenance_matches(hold,job.plan)||job.context!=hold.context)) { return false; }
        }
    }
    return std::all_of(value.jobs.begin(),value.jobs.end(),[&](const auto& job){return !config_branch_job_eligible(value,job)||checked.contains(job.plan.operation_id);});
}
J parse(std::string_view raw) {
    require(!raw.empty()&&raw.size()<=config_branch_registry_max_bytes&&raw.find('\0')==raw.npos&&!raw.starts_with("\xef\xbb\xbf"));
    std::vector<std::set<std::string>> objects; std::size_t events=0;
    return J::parse(raw.begin(),raw.end(),[&](int depth,J::parse_event_t event,J& value){
        require(depth<=16 && ++events<=32768);
        if (event==J::parse_event_t::object_start) { objects.emplace_back(); }
        if (event==J::parse_event_t::key) { require(!objects.empty()&&objects.back().insert(value.get<std::string>()).second); }
        if (event==J::parse_event_t::object_end) { require(!objects.empty()); objects.pop_back(); }
        return true;
    });
}
bool source_known(const ConfigBranchRegistryState& registry,std::string_view branch,const ConfigVersion& source) {
    if (registry.source_branch_id==branch && registry.source.store_id==source.store_id && registry.source.config_epoch==source.config_epoch) { return true; }
    return std::any_of(registry.jobs.begin(),registry.jobs.end(),[&](const auto& job){return config_branch_job_eligible(registry,job)&&job.prepared&&
        job.plan.target_branch_id==branch&&job.plan.target_store_id==source.store_id&&job.plan.target_config_epoch==source.config_epoch;});
}
class RandomIds final : public GenerationIdSource {
public:
    std::optional<std::string> next() override {
        std::array<unsigned char,16> bytes{}; if (RAND_bytes(bytes.data(),static_cast<int>(bytes.size()))!=1) { return {}; }
        constexpr char digits[]="0123456789abcdef"; std::string out(32,'0');
        for (std::size_t i=0;i<bytes.size();++i) { out[2*i]=digits[bytes[i]>>4U];out[2*i+1]=digits[bytes[i]&15U]; }
        return hex(out,32)?std::optional{out}:std::nullopt;
    }
};
bool temporary(std::string_view name) { return name.size()==45 && name.starts_with("registry.")&&hex(name.substr(9,32),32)&&name.ends_with(".tmp"); }
} // namespace

bool config_branch_job_eligible(const ConfigBranchRegistryState& state,const ConfigBranchJob& job) noexcept {
    return !state.barrier && job.reset_epoch==state.reset_epoch && job.reset_generation==state.reset_generation;
}
bool config_branch_maintenance_matches(const ConfigBranchMaintenance& hold,const ConfigBranchForkPlan& plan) noexcept {
    try {
        const auto raw=encode_config_branch_plan(plan);
        return raw&&hold.operation_id==plan.operation_id&&hold.job_id==plan.job_id&&hold.branch_id==plan.source_branch_id&&
            hold.expected==plan.expected_source&&hold.plan_sha256==digest(*raw);
    } catch (...) { return false; }
}
std::optional<std::string> encode_config_branch_registry(const ConfigBranchRegistryState& value) noexcept {
    try {
        if (!valid(value)) { return {}; }
        J jobs=J::array(); std::vector<const ConfigBranchJob*> ordered;
        for (const auto& job:value.jobs) { ordered.push_back(&job); }
        std::sort(ordered.begin(),ordered.end(),[](auto a,auto b){return a->plan.operation_id<b->plan.operation_id;});
        for (const auto* job:ordered) {
            J receipt=nullptr;
            if (job->prepared) {
                auto versions=job->prepared->versions;
                std::sort(versions.begin(),versions.end(),[](const auto& a,const auto& b){return a.binding_id<b.binding_id;});
                J rows=J::array(); for (const auto& row:versions) { rows.push_back(encode(row)); }
                receipt={{"plan_sha256",job->prepared->plan_sha256},{"recovered",job->prepared->recovered},{"inventory_sha256",job->prepared->inventory_sha256},{"reserved_bytes",job->prepared->reserved_bytes},
                    {"limits",encode(job->prepared->limits)},{"versions",std::move(rows)}};
            }
            jobs.push_back({{"reset_epoch",job->reset_epoch},{"reset_generation",std::to_string(job->reset_generation)},{"plan",J::parse(*encode_config_branch_plan(job->plan))},
                {"context",encode(job->context)},{"prepared",std::move(receipt)}});
        }
        J barrier=nullptr;
        if (value.barrier) { barrier={{"branch_id",value.barrier->branch_id},{"operation_id",value.barrier->operation_id},
            {"expected",encode(value.barrier->expected)},{"context",encode(value.barrier->context)}}; }
        J document{{"format","sbk.config.branch-registry"},{"format_version",value.format_version},{"registry_id",value.registry_id},{"reset_epoch",value.reset_epoch},
            {"source_branch_id",value.source_branch_id},{"source",encode(value.source)},{"revision",std::to_string(value.revision)},{"reset_generation",std::to_string(value.reset_generation)},
            {"barrier",std::move(barrier)},{"jobs",std::move(jobs)}};
        if (value.format_version==2) {
            J hold=nullptr;
            if (value.maintenance) {
                const auto& row=*value.maintenance; J release=nullptr;
                if (row.release) { release={{"operation_id",row.release->operation_id},{"context",encode(row.release->context)}}; }
                hold={{"operation_id",row.operation_id},{"job_id",row.job_id},{"plan_sha256",row.plan_sha256},{"branch_id",row.branch_id},
                    {"expected",encode(row.expected)},{"context",encode(row.context)},{"reset_epoch",row.reset_epoch},
                    {"reset_generation",std::to_string(row.reset_generation)},{"release",std::move(release)}};
            }
            document["maintenance"]=std::move(hold);
        }
        auto raw=document.dump(2)+'\n';
        if (raw.size()>config_branch_registry_max_bytes) { return {}; } return raw;
    } catch (...) { return {}; }
}
std::optional<ConfigBranchRegistryState> decode_config_branch_registry(std::string_view raw) noexcept {
    try {
        const auto value=parse(raw);
        const auto format=number(value,"format_version",2); require(format==1||format==2);
        if (format==1) { keys(value,{"format","format_version","registry_id","reset_epoch","source_branch_id","source","revision","reset_generation","barrier","jobs"}); }
        else { keys(value,{"format","format_version","registry_id","reset_epoch","source_branch_id","source","revision","reset_generation","barrier","jobs","maintenance"}); }
        require(text(value,"format")=="sbk.config.branch-registry");
        ConfigBranchRegistryState out{text(value,"registry_id"),text(value,"reset_epoch"),text(value,"source_branch_id"),
            decode_version(value.at("source")),decimal(value.at("revision")),{}, {}};
        out.reset_generation=decimal(value.at("reset_generation"));
        out.format_version=static_cast<unsigned>(format);
        if (format==2&&!value.at("maintenance").is_null()) {
            const auto& hold=value.at("maintenance");
            keys(hold,{"operation_id","job_id","plan_sha256","branch_id","expected","context","reset_epoch","reset_generation","release"});
            ConfigBranchMaintenance row{text(hold,"operation_id"),text(hold,"job_id"),text(hold,"plan_sha256"),text(hold,"branch_id"),
                decode_version(hold.at("expected")),decode_context(hold.at("context")),text(hold,"reset_epoch"),decimal(hold.at("reset_generation")),{}};
            const auto& release=hold.at("release");
            if (!release.is_null()) { keys(release,{"operation_id","context"}); row.release=ConfigBranchMaintenanceRelease{text(release,"operation_id"),decode_context(release.at("context"))}; }
            out.maintenance=std::move(row);
        }
        const auto& barrier=value.at("barrier");
        if (!barrier.is_null()) { keys(barrier,{"branch_id","operation_id","expected","context"});
            out.barrier=ConfigBranchBarrier{text(barrier,"branch_id"),text(barrier,"operation_id"),decode_version(barrier.at("expected")),decode_context(barrier.at("context"))}; }
        const auto& jobs=value.at("jobs"); require(jobs.is_array()&&jobs.size()<=config_branch_job_limit);
        for (const auto& job:jobs) {
            keys(job,{"reset_epoch","reset_generation","plan","context","prepared"}); const auto plan=decode_config_branch_plan(job.at("plan").dump()); require(plan.has_value());
            ConfigBranchJob row{text(job,"reset_epoch"),*plan,decode_context(job.at("context")),{}};
            row.reset_generation=decimal(job.at("reset_generation"));
            const auto& prepared=job.at("prepared");
            if (!prepared.is_null()) {
                keys(prepared,{"plan_sha256","recovered","inventory_sha256","reserved_bytes","limits","versions"});
                ConfigBranchPrepared receipt{text(prepared,"inventory_sha256"),number(prepared,"reserved_bytes",platform::reserved_bytes_limit),decode_limits(prepared.at("limits")),{}};
                receipt.plan_sha256=text(prepared,"plan_sha256");
                require(prepared.at("recovered").is_boolean()); receipt.recovered=prepared.at("recovered").get<bool>();
                require(prepared.at("versions").is_array()&&prepared.at("versions").size()<=config_branch_binding_limit);
                for (const auto& version:prepared.at("versions")) { receipt.versions.push_back(decode_version(version)); }
                row.prepared=std::move(receipt);
            }
            out.jobs.push_back(std::move(row));
        }
        if (!valid(out)) { return {}; } return out;
    } catch (...) { return {}; }
}

struct ConfigBranchRegistry::Impl {
    std::unique_ptr<platform::DurableFiles> files;
    std::unique_ptr<GenerationIdSource> ids;
    std::shared_ptr<const ConfigBranchRegistryState> current;
    std::string raw;
    ConfigBranchRegistryResult result(StoreOutcome outcome,FileError error={}) const { return {outcome,error,current}; }
    platform::FileEntries layout() {
        io(files->check_root()); auto entries=files->list("",10); io(entries); std::size_t temps=0;
        for (const auto& item:entries.entries) {
            if (item.directory || (item.name!="owner.lock"&&item.name!="registry.json"&&!temporary(item.name)) ||
                (item.name=="owner.lock"&&item.bytes) || item.bytes>config_branch_registry_max_bytes) { throw Error{StoreOutcome::recovery_required}; }
            if (temporary(item.name)&&++temps>8) { throw Error{StoreOutcome::capacity}; }
        }
        return entries;
    }
    void check(const FileOperation& op) {
        admitted(op); (void)layout(); if (!current) { throw Error{StoreOutcome::recovery_required}; }
        const auto actual=files->read("registry.json",config_branch_registry_max_bytes); io(actual);
        if (actual.bytes!=raw) { current.reset(); throw Error{StoreOutcome::conflict}; } admitted(op);
    }
    ConfigBranchRegistryResult save(ConfigBranchRegistryState next,const FileOperation& op,bool initial=false) {
        bool replacing=false;
        try {
            if (!initial) { check(op); if (next.revision==UINT64_MAX) { return result(StoreOutcome::revision_exhausted); } ++next.revision; }
            const auto encoded=encode_config_branch_registry(next); if (!encoded) { return result(StoreOutcome::invalid_input); }
            auto snapshot=std::make_shared<const ConfigBranchRegistryState>(std::move(next));
            const auto entries=layout();
            if (std::count_if(entries.entries.begin(),entries.entries.end(),[](const auto& row){return temporary(row.name);})>=8) { return result(StoreOutcome::capacity); }
            std::string name; bool written=false;
            for (unsigned attempt=0;attempt<8;++attempt) {
                admitted(op); const auto nonce=ids->next(); if (!nonce || !hex(*nonce,32)) { throw Error{StoreOutcome::io_failed}; }
                name="registry."+*nonce+".tmp"; const auto write=files->write_new(name,*encoded);
                if (write.error==FileError::exists) { continue; } io(write); written=true; break;
            }
            if (!written) { return result(StoreOutcome::capacity); }
            admitted(op); replacing=true; io(files->replace_file(name,"registry.json")); io(files->sync_directory(""));
            const auto actual=files->read("registry.json",config_branch_registry_max_bytes); io(actual);
            if (actual.bytes!=*encoded) { throw Error{StoreOutcome::conflict}; } admitted(op);
            raw=*encoded; current=std::move(snapshot); return result(StoreOutcome::saved);
        } catch (const Error& error) {
            if (replacing) { current.reset(); raw.clear(); return result(StoreOutcome::commit_indeterminate,error.file); }
            return result(error.outcome,error.file);
        } catch (...) {
            if (replacing) { current.reset(); raw.clear(); }
            return result(replacing?StoreOutcome::commit_indeterminate:StoreOutcome::io_failed,FileError::io);
        }
    }
};
ConfigBranchRegistry::ConfigBranchRegistry(std::unique_ptr<platform::DurableFiles> files,std::unique_ptr<GenerationIdSource> ids) {
    if (!files) { throw std::invalid_argument("missing registry files"); }
    impl_=std::make_unique<Impl>(); impl_->files=std::move(files); impl_->ids=ids?std::move(ids):std::make_unique<RandomIds>();
}
ConfigBranchRegistry::~ConfigBranchRegistry()=default;
std::shared_ptr<const ConfigBranchRegistryState> ConfigBranchRegistry::view() const noexcept { return impl_->current; }
ConfigBranchRegistryResult ConfigBranchRegistry::initialize(ConfigBranchRegistryState state,FileOperation op) {
    auto& p=*impl_;
    try {
        admitted(op); const auto entries=p.layout();
        if (entries.entries.size()!=1 || entries.entries.front().name!="owner.lock" || !state.jobs.empty() || state.barrier || state.revision!=1||state.maintenance||state.format_version!=1) {
            return p.result(StoreOutcome::conflict);
        }
        if (state.reset_generation!=1) { return p.result(StoreOutcome::invalid_input); }
        return p.save(std::move(state),op,true);
    } catch (const Error& error) { return p.result(error.outcome,error.file); }
      catch (...) { return p.result(StoreOutcome::io_failed,FileError::io); }
}
ConfigBranchRegistryResult ConfigBranchRegistry::open(FileOperation op) {
    auto& p=*impl_; p.current.reset(); p.raw.clear();
    try {
        admitted(op); const auto entries=p.layout();
        if (entries.entries.size()==1 && entries.entries.front().name=="owner.lock") { return p.result(StoreOutcome::not_initialized); }
        const auto raw=p.files->read("registry.json",config_branch_registry_max_bytes); io(raw);
        const auto decoded=decode_config_branch_registry(raw.bytes); if (!decoded) { return p.result(StoreOutcome::recovery_required); }
        auto prepared=std::make_shared<const ConfigBranchRegistryState>(*decoded);
        admitted(op); io(p.files->sync_directory("")); admitted(op);
        p.raw=raw.bytes; p.current=std::move(prepared); return p.result(StoreOutcome::loaded);
    } catch (const Error& error) { return p.result(error.outcome,error.file); }
      catch (...) { return p.result(StoreOutcome::recovery_required,FileError::io); }
}
ConfigBranchRegistryResult ConfigBranchRegistry::begin(const ConfigBranchForkPlan& plan,ChangeContext context,FileOperation op) {
    auto& p=*impl_;
    try {
        p.check(op); if (!valid_config_branch_plan(plan)||!valid_change_context(context)) { return p.result(StoreOutcome::invalid_input); }
        if (plan.owner_id!="manager.config" || plan.migration_id!="single-root-to-branches-v1" || plan.source_store_format==3) { return p.result(StoreOutcome::unsupported); }
        if (p.current->barrier) { return p.result(StoreOutcome::maintenance); }
        if (p.current->maintenance&&!p.current->maintenance->release&&
            (!config_branch_maintenance_matches(*p.current->maintenance,plan)||p.current->maintenance->context!=context)) { return p.result(StoreOutcome::maintenance); }
        const auto known=std::find_if(p.current->jobs.begin(),p.current->jobs.end(),[&](const auto& job){return job.plan.operation_id==plan.operation_id;});
        if (known!=p.current->jobs.end()) {
            if (!config_branch_job_eligible(*p.current,*known)) { return p.result(StoreOutcome::maintenance); }
            return p.result(encode_config_branch_plan(known->plan)==encode_config_branch_plan(plan)&&known->context==context?StoreOutcome::loaded:StoreOutcome::conflict);
        }
        if (!source_known(*p.current,plan.source_branch_id,plan.expected_source)) { return p.result(StoreOutcome::conflict); }
        if (p.current->jobs.size()>=config_branch_job_limit) { return p.result(StoreOutcome::capacity); }
        if (plan.target_branch_id==p.current->source_branch_id||plan.target_store_id==p.current->source.store_id||
            std::any_of(p.current->jobs.begin(),p.current->jobs.end(),[&](const auto& job){return job.plan.target_branch_id==plan.target_branch_id||
                job.plan.target_store_id==plan.target_store_id;})) { return p.result(StoreOutcome::conflict); }
        auto next=*p.current; next.jobs.push_back({next.reset_epoch,plan,std::move(context),{},next.reset_generation}); return p.save(std::move(next),op);
    } catch (const Error& error) { return p.result(error.outcome,error.file); }
      catch (...) { return p.result(StoreOutcome::io_failed,FileError::io); }
}
ConfigBranchRegistryResult ConfigBranchRegistry::hold_source(std::uint64_t revision,const ConfigBranchForkPlan& plan,ChangeContext context,FileOperation op) {
    auto& p=*impl_;
    try {
        p.check(op);
        if (!revision||!valid_config_branch_plan(plan)||!valid_change_context(context)) { return p.result(StoreOutcome::invalid_input); }
        if (plan.owner_id!="manager.config"||plan.migration_id!="single-root-to-branches-v1"||plan.source_store_format==3) { return p.result(StoreOutcome::unsupported); }
        if (p.current->barrier) { return p.result(StoreOutcome::maintenance); }
        if (p.current->maintenance) {
            const auto& hold=*p.current->maintenance;
            if (hold.operation_id==plan.operation_id) {
                return p.result(!hold.release&&config_branch_maintenance_matches(hold,plan)&&hold.context==context?StoreOutcome::loaded:StoreOutcome::conflict);
            }
            if (!hold.release) { return p.result(StoreOutcome::maintenance); }
            if (hold.release->operation_id==plan.operation_id) { return p.result(StoreOutcome::conflict); }
        }
        if (revision!=p.current->revision||!source_known(*p.current,plan.source_branch_id,plan.expected_source)||
            std::any_of(p.current->jobs.begin(),p.current->jobs.end(),[&](const auto& job){return job.plan.operation_id==plan.operation_id;})) { return p.result(StoreOutcome::conflict); }
        auto next=*p.current; next.format_version=2;
        next.maintenance=ConfigBranchMaintenance{plan.operation_id,plan.job_id,digest(*encode_config_branch_plan(plan)),plan.source_branch_id,
            plan.expected_source,std::move(context),next.reset_epoch,next.reset_generation,{}};
        return p.save(std::move(next),op);
    } catch (const Error& error) { return p.result(error.outcome,error.file); }
      catch (...) { return p.result(StoreOutcome::io_failed,FileError::io); }
}
ConfigBranchRegistryResult ConfigBranchRegistry::release_source(const ConfigBranchForkPlan& plan,std::string_view operation,ChangeContext context,FileOperation op) {
    auto& p=*impl_;
    try {
        p.check(op);
        if (!hex(operation,32)||operation==plan.operation_id||!valid_change_context(context)) { return p.result(StoreOutcome::invalid_input); }
        if (!p.current->maintenance||!config_branch_maintenance_matches(*p.current->maintenance,plan)) { return p.result(StoreOutcome::conflict); }
        const auto& hold=*p.current->maintenance;
        if (hold.context.actor_id!=context.actor_id||hold.context.source!=context.source) { return p.result(StoreOutcome::conflict); }
        if (hold.release) { return p.result(hold.release->operation_id==operation&&hold.release->context==context?StoreOutcome::loaded:StoreOutcome::conflict); }
        if (p.current->barrier) { return p.result(StoreOutcome::maintenance); }
        if (operation==p.current->reset_epoch||std::any_of(p.current->jobs.begin(),p.current->jobs.end(),[&](const auto& job){return job.plan.operation_id==operation;})) { return p.result(StoreOutcome::conflict); }
        auto next=*p.current; next.maintenance->release=ConfigBranchMaintenanceRelease{std::string(operation),std::move(context)};
        return p.save(std::move(next),op);
    } catch (const Error& error) { return p.result(error.outcome,error.file); }
      catch (...) { return p.result(StoreOutcome::io_failed,FileError::io); }
}
ConfigBranchRegistryResult ConfigBranchRegistry::prepared(std::string_view operation,const ConfigBranchImportResult& imported,StoreLimits limits,FileOperation op) {
    auto& p=*impl_;
    try {
        p.check(op); if (p.current->barrier) { return p.result(StoreOutcome::maintenance); }
        if (p.current->maintenance&&!p.current->maintenance->release&&p.current->maintenance->operation_id!=operation) { return p.result(StoreOutcome::maintenance); }
        auto next=*p.current; const auto job=std::find_if(next.jobs.begin(),next.jobs.end(),[&](const auto& row){return row.plan.operation_id==operation;});
        if (job==next.jobs.end() || !config_branch_job_eligible(next,*job) || job->prepared) { return p.result(StoreOutcome::conflict); }
        if (imported.outcome!=StoreOutcome::saved || !imported.destination || !limits_valid(limits) ||
            imported.plan_sha256!=digest(*encode_config_branch_plan(job->plan)) || imported.source_root==imported.target_root ||
            !imported.source_root.inode || !imported.target_root.inode) { return p.result(StoreOutcome::invalid_input); }
        const auto& actual=*imported.destination;
        // The importing owner supplies this actual result, never an RPC receipt.
        if (actual.control.format_version!=2 || actual.operations.format_version!=2 || actual.reset ||
            actual.bindings.size()!=job->plan.bindings.size()||actual.generations.size()!=job->plan.bindings.size()) { return p.result(StoreOutcome::invalid_input); }
        ConfigBranchPrepared receipt{actual.inventory_sha256,imported.reserved_bytes,limits,{}};
        receipt.plan_sha256=imported.plan_sha256;
        receipt.recovered=imported.recovered;
        for (const auto& binding:actual.bindings) {
            if (binding.confirmed || !binding.pins.empty()) { return p.result(StoreOutcome::invalid_input); }
            receipt.versions.push_back(binding.active);
        }
        job->prepared=std::move(receipt); if (!valid_prepared(*job)) { return p.result(StoreOutcome::invalid_input); }
        return p.save(std::move(next),op);
    } catch (const Error& error) { return p.result(error.outcome,error.file); }
      catch (...) { return p.result(StoreOutcome::io_failed,FileError::io); }
}
ConfigBranchRegistryResult ConfigBranchRegistry::fence_reset(ConfigBranchBarrier barrier,FileOperation op) {
    auto& p=*impl_;
    try {
        p.check(op);
        if (p.current->maintenance&&!p.current->maintenance->release) { return p.result(StoreOutcome::maintenance); }
        if (p.current->barrier) {
            const auto& known=*p.current->barrier;
            return p.result(known.operation_id==barrier.operation_id&&known.branch_id==barrier.branch_id&&known.expected==barrier.expected&&known.context==barrier.context?StoreOutcome::loaded:StoreOutcome::conflict);
        }
        if (!hex(barrier.operation_id,32)||!source_known(*p.current,barrier.branch_id,barrier.expected)) { return p.result(StoreOutcome::conflict); }
        auto next=*p.current; next.barrier=std::move(barrier); return p.save(std::move(next),op);
    } catch (const Error& error) { return p.result(error.outcome,error.file); }
      catch (...) { return p.result(StoreOutcome::io_failed,FileError::io); }
}
ConfigBranchRegistryResult ConfigBranchRegistry::complete_reset(const ConfigResetRecord& actual,FileOperation op) {
    auto& p=*impl_;
    try {
        p.check(op);
        if (!p.current->barrier && p.current->reset_epoch==actual.operation_id && p.current->source==actual.target && actual.phase==ResetPhase::completed) {
            return p.result(StoreOutcome::loaded);
        }
        if (!p.current->barrier || p.current->barrier->operation_id!=actual.operation_id || p.current->barrier->expected!=actual.expected ||p.current->barrier->context!=actual.context||
            actual.phase!=ResetPhase::completed || !version(actual.target)||actual.target.store_id!=actual.expected.store_id||
            actual.target.config_epoch==actual.expected.config_epoch||actual.operation_id==p.current->reset_epoch) { return p.result(StoreOutcome::conflict); }
        auto next=*p.current; next.reset_epoch=actual.operation_id; next.source_branch_id=next.barrier->branch_id;
        if (next.reset_generation==UINT64_MAX) { return p.result(StoreOutcome::revision_exhausted); }
        ++next.reset_generation; next.source=actual.target; next.barrier.reset(); return p.save(std::move(next),op);
    } catch (const Error& error) { return p.result(error.outcome,error.file); }
      catch (...) { return p.result(StoreOutcome::io_failed,FileError::io); }
}
} // namespace sbk::edge::storage
