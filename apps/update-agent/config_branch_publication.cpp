#include <sbk_edge/update/config_branch_publication.hpp>
#include <sbk_edge/storage/config_branch_abandonment.hpp>
#include "config_branch_job.hpp"
#include <openssl/rand.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <limits>
#include <new>
#include <stdexcept>

namespace sbk::edge::update {
namespace {
using storage::StoreOutcome;
using platform::FileError;
constexpr std::string_view context_file="install-context.json",selection_file="selection.json";
constexpr std::string_view retiring_suffix=".retiring";
constexpr std::size_t metadata_limit=16U*1024U,temporary_limit=8;
struct Failure {StoreOutcome outcome;FileError error{FileError::none};};
void need(bool condition,StoreOutcome outcome=StoreOutcome::conflict){if(!condition){throw Failure{outcome};}}
bool live(const storage::FileOperation& op) noexcept {
    return !op.stop.stop_requested()&&std::chrono::steady_clock::now()<op.deadline&&
        (!op.admitted||op.admitted(op.admission_context))&&!op.stop.stop_requested()&&std::chrono::steady_clock::now()<op.deadline;
}
void alive(const storage::FileOperation& op){need(live(op),StoreOutcome::cancelled);}
bool admitted(const void* raw) noexcept {return live(*static_cast<const storage::FileOperation*>(raw));}
void io(platform::FileResult result){
    if(result.ok()){return;}
    throw Failure{result.error==FileError::no_space||result.error==FileError::limit?StoreOutcome::capacity:
        result.error==FileError::cancelled?StoreOutcome::cancelled:result.error==FileError::unsupported?StoreOutcome::unsupported:StoreOutcome::io_failed,result.error};
}
bool hex(std::string_view s){return s.size()==32&&s.find_first_not_of('0')!=s.npos&&s.find_first_not_of("0123456789abcdef")==s.npos;}
bool temporary(std::string_view name,std::string_view prefix){
    return name.starts_with(prefix)&&name.ends_with(".tmp")&&name.size()==prefix.size()+36&&hex(name.substr(prefix.size(),32));
}
std::string nonce(){
    std::array<unsigned char,16> bytes{};need(RAND_bytes(bytes.data(),static_cast<int>(bytes.size()))==1,StoreOutcome::io_failed);
    constexpr char digits[]="0123456789abcdef";std::string value(32,'0');
    for(std::size_t i=0;i<bytes.size();++i){value[2*i]=digits[bytes[i]>>4U];value[2*i+1]=digits[bytes[i]&15U];}
    need(hex(value),StoreOutcome::io_failed);return value;
}
template<class Rows> auto find(Rows& rows,std::string_view slot){return std::find_if(rows.begin(),rows.end(),[&](const auto& row){return row.slot==slot;});}
storage::ConfigInstalledSlot installed(const storage::ConfigBranchSlotSelection& row){return {row.slot,row.release_sha256,row.install_generation,row.install_operation_id,row.job_id};}
bool coherent(const storage::ConfigInstallContext& context,const storage::ConfigBranchSelections& selections,std::string_view skip={}){
    for(const auto& row:context.slots){if(row.slot==skip){continue;}const auto selected=find(selections.slots,row.slot);if(selected==selections.slots.end()||row!=installed(*selected)){return false;}}
    for(const auto& row:selections.slots){if(row.slot!=skip&&find(context.slots,row.slot)==context.slots.end()){return false;}}
    return true;
}
template<class Rows,class Row> void set(Rows& rows,Row row){const auto old=find(rows,row.slot);if(old==rows.end()){rows.push_back(std::move(row));}else{*old=std::move(row);}}
struct Current {
    std::string context_raw;
    std::shared_ptr<const storage::ConfigInstallContext> context;
    std::shared_ptr<const storage::ConfigBranchSelectionDocument> selection;
};
struct Proposal {bool context_done{},selection_done{};std::string context,selection;};
void validate_request(const RootConfigPublicationRequest& request){
    need(request.context_revision&&request.selection_revision&&request.source_slot!=request.target.slot&&request.target.prepared&&
        request.target.install_generation&&request.target.install_operation_id&&request.target.job_id,StoreOutcome::invalid_input);
    need(*request.target.install_operation_id!=request.target.prepared->operation_id,StoreOutcome::invalid_input);
    need(request.context_revision<std::numeric_limits<std::uint64_t>::max()&&request.selection_revision<std::numeric_limits<std::uint64_t>::max(),StoreOutcome::revision_exhausted);
}
Proposal propose(const Current& old,const RootConfigPublicationRequest& request){
    validate_request(request);
    const auto& selections=old.selection->selections();const auto& context=*old.context;
    need(find(selections.slots,request.source_slot)!=selections.slots.end());need(coherent(context,selections,request.target.slot));
    const auto installed_target=installed(request.target);const auto old_c=find(context.slots,request.target.slot);const auto old_s=find(selections.slots,request.target.slot);
    const bool context_done=context.revision==request.context_revision+1&&old_c!=context.slots.end()&&*old_c==installed_target;
    const bool selection_done=selections.revision==request.selection_revision+1&&old_s!=selections.slots.end()&&*old_s==request.target;
    need((context_done||context.revision==request.context_revision)&&(selection_done||selections.revision==request.selection_revision)&&(!selection_done||context_done));
    if(!context_done){need(coherent(context,selections));}
    if(!selection_done){
        for(const auto& row:context.slots){if(row.slot!=request.target.slot||!context_done){need(row.generation<request.target.install_generation);}}
        if(old_s!=selections.slots.end()){need(old_s->install_generation<request.target.install_generation);}
        for(const auto& row:selections.slots){if(row.slot!=request.target.slot){need(row.branch_id!=request.target.branch_id&&
            row.initial_version.store_id!=request.target.initial_version.store_id&&row.initial_version.config_epoch!=request.target.initial_version.config_epoch);}}
    }
    auto next_context=context;set(next_context.slots,installed_target);next_context.revision=request.context_revision+1;
    auto next_selection=selections;set(next_selection.slots,request.target);next_selection.revision=request.selection_revision+1;
    const auto a=storage::encode_config_install_context(next_context),b=storage::encode_config_branch_selections(next_selection);need(a&&b,StoreOutcome::invalid_input);
    return {context_done,selection_done,context_done?old.context_raw:*a,selection_done?std::string(old.selection->bytes()):*b};
}
platform::FileEntries layout(platform::DurableFiles& fs,std::string_view main,std::string_view prefix){
    io(fs.check_root());auto rows=fs.list("",temporary_limit+2);io(rows);std::size_t temps=0;
    for(const auto& row:rows.entries){
        need(!row.directory&&row.bytes<=metadata_limit&&
            ((row.name=="owner.lock"&&row.bytes==0)||row.name==main||temporary(row.name,prefix)),StoreOutcome::recovery_required);
        if(temporary(row.name,prefix)){++temps;}
    }need(temps<=temporary_limit,StoreOutcome::capacity);return rows;
}
void exact(platform::DurableFiles& fs,std::string_view path,std::string_view expected){const auto actual=fs.read(path,metadata_limit);io(actual);need(actual.bytes==expected);}
struct Stage {
    std::string name;
    std::unique_ptr<platform::ReservedFiles> reservation;
    bool write{};
    std::unique_ptr<platform::ReservedRecords> records{};
    const platform::RecordReservationInventory* identity{};
    bool sealed{};
};
Stage reserve(platform::DurableFiles& fs,std::string_view main,std::string_view prefix,std::string_view bytes,
    bool active,std::uint64_t floor,const storage::FileOperation& op){
    alive(op);const auto entries=layout(fs,main,prefix);std::string name;bool fresh=false;
    if(active){name=main;}else{
        for(const auto& row:entries.entries){if(temporary(row.name,prefix)&&row.bytes==bytes.size()){
            const auto actual=fs.read(row.name,metadata_limit);io(actual);if(actual.bytes==bytes&&(name.empty()||row.name<name)){name=row.name;}
        }}
        if(name.empty()){
            need(std::count_if(entries.entries.begin(),entries.entries.end(),[&](const auto& row){return temporary(row.name,prefix);})<static_cast<std::ptrdiff_t>(temporary_limit),StoreOutcome::capacity);
            name=std::string(prefix)+nonce()+".tmp";fresh=true;
        }
    }
    const std::array allocation{platform::FileAllocation{name,bytes.size()}};
    auto reserved=fresh?fs.reserve_new_files(allocation,floor,{admitted,&op}):fs.confirm_existing_files(allocation,floor,{admitted,&op});
    io(reserved);need(bool(reserved.files),StoreOutcome::unsupported);alive(op);
    return {std::move(name),std::move(reserved.files),fresh};
}
void write(Stage& stage,std::string_view bytes,const storage::FileOperation& op){
    if(stage.sealed){alive(op);return;}
    if(stage.records){alive(op);io(stage.records->write_record(stage.name,{bytes.data(),bytes.size()},{admitted,&op}));alive(op);return;}
    alive(op);if(stage.write){io(stage.reservation->append(stage.name,{bytes.data(),bytes.size()},{admitted,&op}));}
    io(stage.reservation->finish({admitted,&op}));alive(op);
}
void verify(platform::DurableFiles& fs,const Stage& stage,std::string_view name,std::string_view bytes,const storage::FileOperation& op){
    alive(op);if(stage.identity){io(fs.verify_reserved_record(*stage.identity,stage.identity->records.front().path,name,{bytes.data(),bytes.size()},{admitted,&op}));}
    else{exact(fs,name,bytes);}alive(op);
}
Stage job_stage(platform::DurableFiles& fs,const platform::RecordReservationInventory& identity,std::string_view main,
    std::string_view wanted,bool done,std::unique_ptr<platform::ReservedRecords> capacity,std::uint64_t floor,const storage::FileOperation& op){
    need(identity.records.size()==1,StoreOutcome::recovery_required);const auto& row=identity.records.front();const std::string name=done?std::string(main):row.path;
    if(done){const auto extra=fs.read(row.path,metadata_limit);need(extra.error==FileError::missing,StoreOutcome::recovery_required);}
    const auto actual=fs.read(name,metadata_limit);io(actual);Stage out{name,{},false,{},&identity};
    if(done||actual.bytes==wanted){
        verify(fs,out,name,wanted,op);const std::array allocation{platform::FileAllocation{name,wanted.size()}};
        auto confirmation=fs.confirm_existing_files(allocation,floor,{admitted,&op});io(confirmation);need(bool(confirmation.files),StoreOutcome::unsupported);
        io(confirmation.files->finish({admitted,&op}));verify(fs,out,name,wanted,op);
        out.reservation=std::move(confirmation.files);out.sealed=true;return out;
    }
    const std::string zero(static_cast<std::size_t>(row.capacity_bytes),'\0');need(actual.bytes==zero,StoreOutcome::recovery_required);verify(fs,out,name,zero,op);
    if(capacity){io(fs.verify_unused_records(identity,{admitted,&op}));}
    else{auto reopened=fs.open_unused_records(identity,floor,{admitted,&op});io(reopened);need(bool(reopened.files),StoreOutcome::unsupported);capacity=std::move(reopened.files);}
    out.records=std::move(capacity);return out;
}
void verify_job_record(platform::DurableFiles& fs,const platform::RecordReservationInventory& identity,std::string_view main,
    std::string_view wanted,bool done,const storage::FileOperation& op){
    need(identity.records.size()==1,StoreOutcome::recovery_required);const auto& row=identity.records.front();
    const std::string name=done?std::string(main):row.path;const auto actual=fs.read(name,metadata_limit);io(actual);
    if(done){need(fs.read(row.path,metadata_limit).error==FileError::missing,StoreOutcome::recovery_required);}
    const bool unused=!done&&actual.bytes.size()==row.capacity_bytes&&actual.bytes.find_first_not_of('\0')==std::string::npos;
    need(actual.bytes==wanted||unused,StoreOutcome::recovery_required);
    io(fs.verify_reserved_record(identity,row.path,name,{actual.bytes.data(),actual.bytes.size()},{admitted,&op}));
    if(unused){io(fs.verify_unused_records(identity,{admitted,&op}));}
    alive(op);
}
void verify_unused_stage(platform::DurableFiles& fs,const platform::RecordReservationInventory& inventory,
    const storage::FileOperation& op) {
    alive(op);
    const auto root=fs.root_identity();io(root);
    need(root.identity==inventory.root&&inventory.records.size()==1);
    const auto checked=fs.verify_unused_records(inventory,{admitted,&op});
    if(checked.error==FileError::unsafe||checked.error==FileError::missing){
        throw Failure{StoreOutcome::recovery_required,checked.error};
    }
    io(checked);
    alive(op);
}
std::pair<platform::FileNodeId,platform::FileNodeId> extent_root(platform::DurableFiles& fs,
    std::string_view main,std::string_view prefix) {
    const auto root=fs.root_identity();io(root);
    const auto entries=layout(fs,main,prefix);
    const auto lock=std::ranges::find(entries.entries,"owner.lock",&platform::FileEntry::name);
    need(lock!=entries.entries.end()&&lock->identity.inode&&lock->identity.device==root.identity.device);
    return {root.identity,lock->identity};
}
std::string job_directory(std::string_view id,bool pending){return "reservation-"+std::string(id)+(pending?".next":"");}
platform::FileEntries jobs_layout(platform::DurableFiles& fs){
    io(fs.check_root());auto entries=fs.list("",detail::metadata_job_limit+1);io(entries);
    for(const auto& row:entries.entries){if(row.name=="owner.lock"){need(!row.directory&&row.bytes==0,StoreOutcome::recovery_required);continue;}
        auto name=std::string_view(row.name);
        if(name.ends_with(retiring_suffix)){
            name.remove_suffix(retiring_suffix.size());
            need(std::ranges::none_of(entries.entries,[&](const auto& other){
                return other.name==name || (other.name.ends_with(".next") &&
                    std::string_view(other.name).substr(0,other.name.size()-5)==name);
            }),StoreOutcome::recovery_required);
        }else if(name.ends_with(".next")){name.remove_suffix(5);}
        need(row.directory&&name.starts_with("reservation-")&&hex(name.substr(12)),StoreOutcome::recovery_required);
    }return entries;
}
std::pair<detail::MetadataJob,std::string> read_job(platform::DurableFiles& fs,std::string_view directory,const storage::FileOperation& op,
    platform::FileEntry* pinned=nullptr){
    alive(op);const auto entries=fs.list(directory,1);io(entries);need(entries.entries.size()==1&&entries.entries[0].name=="manifest.json"&&
        !entries.entries[0].directory&&entries.entries[0].bytes<=detail::metadata_job_max_bytes,StoreOutcome::recovery_required);
    const auto raw=fs.read(std::string(directory)+"/manifest.json",detail::metadata_job_max_bytes);io(raw);
    const auto parsed=detail::decode_metadata_job(raw.bytes);need(bool(parsed),StoreOutcome::recovery_required);
    need(detail::encode_metadata_job(*parsed)==raw.bytes,StoreOutcome::recovery_required);
    if(pinned){*pinned=entries.entries.front();}
    alive(op);return {*parsed,raw.bytes};
}
}
struct RootConfigReservation::State {
    State(std::string value,RootConfigPublicationRequest binding):id(std::move(value)),request(std::move(binding)){}
    const std::string id;const RootConfigPublicationRequest request;std::atomic<bool> live{true},complete{false};
};
RootConfigReservation::RootConfigReservation(std::shared_ptr<State> state):state_(std::move(state)){}
const std::string& RootConfigReservation::id() const noexcept{return state_->id;}
const RootConfigPublicationRequest& RootConfigReservation::request() const noexcept{return state_->request;}
bool RootConfigReservation::valid() const noexcept{return state_->live.load(std::memory_order_acquire);}
bool RootConfigReservation::metadata_complete() const noexcept{return valid()&&state_->complete.load(std::memory_order_acquire);}
struct RootConfigPublisher::Impl {
    std::shared_ptr<storage::BranchAbandonmentIndex> abandonment;
    void admit(const RootConfigPublicationRequest& request,const storage::FileOperation& op) {
        if(!abandonment){return;}
        const auto& target=request.target;
        const auto result=abandonment->admit(target.prepared?target.prepared->operation_id:"",
            target.job_id.value_or(""),target.branch_id,op);
        need(result==StoreOutcome::loaded,result);
        if(target.install_operation_id){
            const auto install=abandonment->admit(*target.install_operation_id,target.job_id.value_or(""),target.branch_id,op);
            need(install==StoreOutcome::loaded,install);
        }
    }
    std::unique_ptr<platform::DurableFiles> context_fs,selection_fs,jobs_fs;
    struct Active {
        detail::MetadataJob record;
        std::unique_ptr<platform::ReservedRecords> context,selection;
        std::shared_ptr<const RootConfigReservation> proof;
    };
    std::unique_ptr<Active> active;
    void invalidate(){if(active){active->proof->state_->live.store(false,std::memory_order_release);active.reset();}}
    void check_floor(const storage::FileOperation& op){
        for(auto* files:{context_fs.get(),selection_fs.get(),jobs_fs.get()}){
            alive(op);
            const auto space=files->space();io(space);
            if(space.available_bytes<floor){throw Failure{StoreOutcome::capacity,FileError::no_space};}
        }
        alive(op);
    }
    void check_job(const Current& current,const detail::MetadataJob& job,const Proposal& wanted,const storage::FileOperation& op){
        need(wanted.context==job.context_after&&wanted.selection==job.selection_after);
        if(!wanted.context_done){need(detail::metadata_sha256(current.context_raw)==job.context_before_sha256);}
        if(!wanted.selection_done){need(detail::metadata_sha256(current.selection->bytes())==job.selection_before_sha256);}
        verify_job_record(*context_fs,job.context,context_file,wanted.context,wanted.context_done,op);
        verify_job_record(*selection_fs,job.selection,selection_file,wanted.selection,wanted.selection_done,op);
    }
    RootConfigJobPhase observe_job(const Current& current,const detail::MetadataJob& job,const storage::FileOperation& op){
        const auto wanted=propose(current,job.request);
        check_job(current,job,wanted,op);
        return wanted.selection_done?RootConfigJobPhase::committed:
            wanted.context_done?RootConfigJobPhase::context_published:RootConfigJobPhase::reserved;
    }
    void check_active(const Current& current,const storage::FileOperation& op){
        if(!active){return;}need(active->proof->valid(),StoreOutcome::maintenance);
        const auto& job=active->record;const auto loaded=read_job(*jobs_fs,job_directory(job.id,false),op);
        need(detail::encode_metadata_job(job)==loaded.second,StoreOutcome::recovery_required);
        check_job(current,job,propose(current,job.request),op);
        check_floor(op);
    }
    void check_job_root() const {
        need(bool(jobs_fs),StoreOutcome::unsupported);
        const auto jobs=jobs_fs->root_identity(),context=context_fs->root_identity(),selection=selection_fs->root_identity();
        io(jobs);io(context);io(selection);
        need(jobs.identity!=context.identity&&jobs.identity!=selection.identity,StoreOutcome::invalid_input);
    }
    std::uint64_t floor{};
    Current load(const storage::FileOperation& op,RootMetadataRead mode=RootMetadataRead::reconcile){
        alive(op);const auto a=context_fs->root_identity(),b=selection_fs->root_identity();io(a);io(b);
        need(a.identity!=b.identity,StoreOutcome::invalid_input);
        (void)layout(*context_fs,context_file,"install-");(void)layout(*selection_fs,selection_file,"selection-");
        const auto context=context_fs->read(context_file,metadata_limit),selection=selection_fs->read(selection_file,metadata_limit);
        if(context.error==FileError::missing||selection.error==FileError::missing){throw Failure{StoreOutcome::recovery_required,FileError::missing};}
        io(context);io(selection);const auto parsed=storage::parse_config_install_context(context.bytes);
        const auto selected=storage::parse_config_branch_selections(selection.bytes);
        need(bool(parsed.context),parsed.error==storage::ConfigInstallContextError::capacity?StoreOutcome::capacity:StoreOutcome::recovery_required);
        need(bool(selected.document),selected.error==storage::ConfigBranchSelectionError::capacity?StoreOutcome::capacity:
            selected.error==storage::ConfigBranchSelectionError::hash_failed?StoreOutcome::io_failed:StoreOutcome::recovery_required);
        if(mode==RootMetadataRead::reconcile){io(context_fs->sync_directory(""));io(selection_fs->sync_directory(""));}alive(op);
        exact(*context_fs,context_file,context.bytes);exact(*selection_fs,selection_file,selection.bytes);alive(op);
        return {context.bytes,parsed.context,selected.document};
    }
};
RootConfigPublisher::RootConfigPublisher(std::unique_ptr<platform::DurableFiles> context,std::unique_ptr<platform::DurableFiles> selection,std::uint64_t floor)
    :impl_(std::make_unique<Impl>()){
    if(!context||!selection||!floor){throw std::invalid_argument("root_config_publication_options");}
    impl_->context_fs=std::move(context);impl_->selection_fs=std::move(selection);impl_->floor=floor;
}
RootConfigPublisher::RootConfigPublisher(std::unique_ptr<platform::DurableFiles> context,std::unique_ptr<platform::DurableFiles> selection,
    std::unique_ptr<platform::DurableFiles> jobs,std::uint64_t floor,std::shared_ptr<storage::BranchAbandonmentIndex> abandonment)
    :RootConfigPublisher(std::move(context),std::move(selection),floor){
    if(!jobs){throw std::invalid_argument("root_config_job_options");}impl_->jobs_fs=std::move(jobs);
    impl_->abandonment=std::move(abandonment);
}
RootConfigPublisher::~RootConfigPublisher(){impl_->invalidate();}
std::shared_ptr<storage::BranchAbandonmentIndex> RootConfigPublisher::abandonment_index() const noexcept{return impl_->abandonment;}
RootConfigPublicationResult RootConfigPublisher::inspect(storage::FileOperation op,RootMetadataRead mode){
    try{const auto current=impl_->load(op,mode);impl_->check_active(current,op);const bool complete=coherent(*current.context,current.selection->selections());
        return {complete?StoreOutcome::loaded:StoreOutcome::maintenance,{},complete?RootConfigPublicationPhase::complete:RootConfigPublicationPhase::incomplete,
            false,current.context,current.selection,impl_->active?impl_->active->proof:nullptr};
    }catch(const Failure& e){impl_->invalidate();return {e.outcome,e.error};}catch(const std::bad_alloc&){impl_->invalidate();return {StoreOutcome::capacity};}catch(...){impl_->invalidate();return {StoreOutcome::recovery_required,FileError::io};}
}
RootConfigReservationResult RootConfigPublisher::reserve_job(std::string_view id,const RootConfigPublicationRequest& request,storage::FileOperation op){
    return acquire_job(id,&request,op);
}
RootConfigReservationResult RootConfigPublisher::open_job(std::string_view id,storage::FileOperation op){
    return acquire_job(id,nullptr,op);
}
std::optional<RootConfigJobObservation> RootConfigPublisher::read_job_state(std::string_view id,storage::FileOperation op){
    auto& publisher=*impl_;
    try {
        alive(op);
        need(hex(id),StoreOutcome::invalid_input);
        publisher.check_job_root();
        const auto entries=jobs_layout(*publisher.jobs_fs);
        const auto finalized=job_directory(id,false),pending=job_directory(id,true);
        need(std::none_of(entries.entries.begin(),entries.entries.end(),[&](const auto& row){return row.name==pending;}));
        const auto [job,manifest]=read_job(*publisher.jobs_fs,finalized,op);
        need(job.id==id);
        const auto current=publisher.load(op,RootMetadataRead::read_only);
        const auto phase=publisher.observe_job(current,job,op);
        exact(*publisher.jobs_fs,finalized+"/manifest.json",manifest);
        alive(op);
        return RootConfigJobObservation{job.request,phase};
    } catch (...) {
        return std::nullopt;
    }
}
RootConfigJobInventory RootConfigPublisher::inspect_jobs(storage::FileOperation op){
    auto& publisher=*impl_;
    constexpr auto limit=detail::metadata_job_limit;
    try {
        alive(op);publisher.check_job_root();
        const auto current=publisher.load(op,RootMetadataRead::read_only);
        const auto entries=jobs_layout(*publisher.jobs_fs);
        const auto root=publisher.jobs_fs->root_identity();io(root);
        const auto lock=std::ranges::find(entries.entries,"owner.lock",&platform::FileEntry::name);
        need(lock!=entries.entries.end() && lock->identity.inode && lock->identity.device==root.identity.device);
        RootConfigJobInventory result{StoreOutcome::loaded,{},limit,{}};
        for(const auto& entry:entries.entries){
            if(entry.name=="owner.lock"){continue;}
            const bool pending=entry.name.ends_with(".next");
            RootConfigJobInventoryRow row{entry.name.substr(12,32),pending,{},{},0};
            if(entry.name.ends_with(retiring_suffix)){
                row.retiring=true;
                result.jobs.push_back(std::move(row));
                continue;
            }
            try {
                platform::FileEntry pinned;
                const auto [job,manifest]=read_job(*publisher.jobs_fs,entry.name,op,&pinned);
                need(job.id==row.reservation_id,StoreOutcome::recovery_required);
                const auto path=entry.name+"/manifest.json";
                const auto unchanged=publisher.jobs_fs->read(path,detail::metadata_job_max_bytes);io(unchanged);
                need(unchanged.bytes==manifest,StoreOutcome::recovery_required);
                row.request=job.request;
                row.declared_stage_bytes=job.context.records.front().capacity_bytes+job.selection.records.front().capacity_bytes;
                if(!pending&&std::ranges::none_of(entries.entries,[&](const auto& item){return item.name==job_directory(row.reservation_id,true);})){
                    const auto actual=publisher.jobs_fs->list(entry.name,1);io(actual);
                    need(actual.entries.size()==1 && actual.entries.front()==pinned && entry.identity.inode && pinned.identity.inode &&
                        pinned.identity.device==entry.identity.device && entry.identity.device==root.identity.device);
                    row.retention_binding=RootConfigJobRetentionBinding{root.identity,lock->identity,entry.identity,pinned.identity,
                        detail::metadata_sha256(manifest)};
                    row.observed_phase=publisher.observe_job(current,job,op);
                }
            }catch(Failure f){if(f.outcome==StoreOutcome::cancelled){throw;}}
            result.jobs.push_back(std::move(row));
        }
        const auto latest=jobs_layout(*publisher.jobs_fs);
        const auto latest_root=publisher.jobs_fs->root_identity();io(latest_root);
        need(latest_root.identity==root.identity && std::ranges::is_permutation(entries.entries,latest.entries),StoreOutcome::recovery_required);
        exact(*publisher.context_fs,context_file,current.context_raw);
        exact(*publisher.selection_fs,selection_file,current.selection->bytes());
        alive(op);return result;
    }catch(const Failure& f){return {f.outcome,f.error,limit,{}};}
     catch(const std::bad_alloc&){return {StoreOutcome::capacity,{},limit,{}};}
     catch(...){return {StoreOutcome::recovery_required,FileError::io,limit,{}};}
}
std::optional<RootConfigUnusedMetadata> RootConfigPublisher::inspect_unused_metadata(
    const RootConfigJobInventoryRow& expected,storage::FileOperation op) {
    auto& p=*impl_;
    try {
        need(hex(expected.reservation_id)&&expected.request&&expected.retention_binding&&
            expected.observed_phase==RootConfigJobPhase::reserved&&!expected.pending&&!expected.retiring&&!p.active);
        p.check_job_root();
        const auto directory=job_directory(expected.reservation_id,false);
        const auto current=p.load(op,RootMetadataRead::read_only);
        const auto inventory=jobs_layout(*p.jobs_fs);
        const auto attached=std::ranges::find(inventory.entries,directory,&platform::FileEntry::name);
        const auto lock=std::ranges::find(inventory.entries,"owner.lock",&platform::FileEntry::name);
        const auto root=p.jobs_fs->root_identity();io(root);
        const auto& binding=*expected.retention_binding;
        need(attached!=inventory.entries.end()&&attached->identity==binding.reservation&&
            lock!=inventory.entries.end()&&lock->identity==binding.container_lock&&root.identity==binding.container&&
            std::ranges::find(inventory.entries,job_directory(expected.reservation_id,true),&platform::FileEntry::name)==inventory.entries.end());
        platform::FileEntry file;
        const auto [job,raw]=read_job(*p.jobs_fs,directory,op,&file);
        need(job.id==expected.reservation_id&&job.request==expected.request&&file.identity==binding.manifest&&
            detail::metadata_sha256(raw)==binding.manifest_sha256&&p.observe_job(current,job,op)==RootConfigJobPhase::reserved);
        const auto [context,context_lock]=extent_root(*p.context_fs,context_file,"install-");
        const auto [selection,selection_lock]=extent_root(*p.selection_fs,selection_file,"selection-");
        need(job.context.root==context&&job.context.owner_lock==context_lock&&
            job.selection.root==selection&&job.selection.owner_lock==selection_lock);
        verify_unused_stage(*p.context_fs,job.context,op);
        verify_unused_stage(*p.selection_fs,job.selection,op);
        exact(*p.context_fs,context_file,current.context_raw);
        exact(*p.selection_fs,selection_file,current.selection->bytes());
        alive(op);
        return RootConfigUnusedMetadata{job.context_before_sha256,{context,context_lock,selection,selection_lock}};
    } catch (...) { return {}; }
}
RootConfigJobReclaimResult RootConfigPublisher::reclaim_retired(const RootConfigJobRetirement& retirement,storage::FileOperation op){
    return reclaim_job(retirement,nullptr,op);
}
RootConfigJobReclaimResult RootConfigPublisher::reclaim_unused(const storage::BranchAbandonmentRecord& record,storage::FileOperation op){
    if(!record.pre_effect||!impl_->abandonment){return {StoreOutcome::invalid_input};}
    const auto cancel=impl_->abandonment->read(record.identity.operation,op);
    if(cancel.outcome!=StoreOutcome::loaded||cancel.record!=record||cancel.completed){return {StoreOutcome::conflict};}
    const auto& cut=*record.pre_effect;
    return reclaim_job({cut.metadata_id,record.identity.job,cut.generation,cut.metadata},&record,op);
}
RootConfigJobReclaimResult RootConfigPublisher::reclaim_job(const RootConfigJobRetirement& retirement,
    const storage::BranchAbandonmentRecord* cancellation,storage::FileOperation op){
    auto& p=*impl_;
    try{
        need(hex(retirement.reservation_id)&&hex(retirement.job_id)&&retirement.generation&&
            retirement.reservation_id!=retirement.job_id,StoreOutcome::invalid_input);
        need(!p.active,StoreOutcome::maintenance);
        p.check_job_root();
        auto& files=*p.jobs_fs;
        const auto& expected=retirement.binding;
        const std::array identities{expected.container,expected.container_lock,expected.reservation,expected.manifest};
        for(auto it=identities.begin();it!=identities.end();++it){
            need(it->device==expected.container.device&&it->inode&&std::find(identities.begin(),it,*it)==it,
                StoreOutcome::invalid_input);
        }
        const auto state=p.load(op,RootMetadataRead::read_only);
        const auto* cut=cancellation?&*cancellation->pre_effect:nullptr;
        need(state.context->slots.size()==2&&coherent(*state.context,state.selection->selections()),StoreOutcome::maintenance);
        if(cut){
            need(state.selection->sha256()==cancellation->selection_sha256&&
                detail::metadata_sha256(state.context_raw)==cut->context_sha256&&
                std::ranges::none_of(state.context->slots,[&](const auto& slot){return slot.job_id==retirement.job_id||
                    slot.operation_id==cut->installation_operation;}),StoreOutcome::conflict);
        }else{
            need(std::ranges::all_of(state.context->slots,[&](const auto& slot){return slot.generation>retirement.generation&&
                slot.job_id!=retirement.job_id;}),StoreOutcome::maintenance);
        }
        const auto original=job_directory(retirement.reservation_id,false);
        const auto pending=job_directory(retirement.reservation_id,true);
        const auto detached=original+std::string(retiring_suffix);
        const auto check_anchors=[&]{
            alive(op);
            exact(*p.context_fs,context_file,state.context_raw);
            exact(*p.selection_fs,selection_file,state.selection->bytes());
            if(cut){
                const auto [a,a_lock]=extent_root(*p.context_fs,context_file,"install-");
                const auto [b,b_lock]=extent_root(*p.selection_fs,selection_file,"selection-");
                need(storage::BranchMetadataExtentRoots{a,a_lock,b,b_lock}==cut->extent_roots);
            }
        };
        const auto sync_absent_extents=[&]{
            if(!cut){return;}
            check_anchors();
            need(p.context_fs->read("install-"+retirement.reservation_id+".tmp",metadata_limit).error==FileError::missing&&
                p.selection_fs->read("selection-"+retirement.reservation_id+".tmp",metadata_limit).error==FileError::missing);
            io(p.context_fs->sync_directory(""));io(p.selection_fs->sync_directory(""));alive(op);
        };
        const auto read_layout=[&]{
            check_anchors();
            const auto root=files.root_identity();io(root);
            auto current=jobs_layout(files);
            const auto lock=std::ranges::find(current.entries,"owner.lock",&platform::FileEntry::name);
            need(root.identity==expected.container&&lock!=current.entries.end()&&lock->identity==expected.container_lock&&
                std::ranges::find(current.entries,pending,&platform::FileEntry::name)==current.entries.end(),
                StoreOutcome::recovery_required);
            return current;
        };
        auto entries=read_layout();
        const auto check_manifest=[&](std::string_view directory){
            platform::FileEntry manifest;
            const auto [job,raw]=read_job(files,directory,op,&manifest);
            need(job.id==retirement.reservation_id&&job.request.target.job_id==retirement.job_id&&
                job.request.target.install_generation==retirement.generation&&manifest.identity==expected.manifest&&
                detail::metadata_sha256(raw)==expected.manifest_sha256,StoreOutcome::recovery_required);
            const auto latest=files.list(directory,1);io(latest);
            need(latest.entries.size()==1&&latest.entries.front()==manifest,StoreOutcome::recovery_required);
            return job;
        };
        const auto attached=std::ranges::find(entries.entries,original,&platform::FileEntry::name);
        if(attached!=entries.entries.end()){
            need(attached->identity==expected.reservation,StoreOutcome::recovery_required);
            const auto job=check_manifest(original);
            if(cut){
                need(job.request.target.install_operation_id==cut->installation_operation&&
                    p.observe_job(state,job,op)==RootConfigJobPhase::reserved);
                verify_unused_stage(*p.context_fs,job.context,op);
                verify_unused_stage(*p.selection_fs,job.selection,op);
            }
            const auto latest=read_layout();
            need(std::ranges::is_permutation(entries.entries,latest.entries),StoreOutcome::recovery_required);
            alive(op);
            io(files.publish_directory(original,detached));
            entries=read_layout();
            need(std::ranges::find(entries.entries,detached,&platform::FileEntry::name)!=entries.entries.end(),
                StoreOutcome::recovery_required);
        }
        const auto found=std::ranges::find(entries.entries,detached,&platform::FileEntry::name);
        if(found!=entries.entries.end()){
            need(found->identity==expected.reservation,StoreOutcome::recovery_required);
            io(files.sync_directory(""));
            const auto remaining=files.list(detached,1);io(remaining);
            if(!remaining.entries.empty()){
                const auto job=check_manifest(detached);
                if(cut){
                    need(job.request.target.install_operation_id==cut->installation_operation&&
                        job.context_before_sha256==cut->context_sha256&&job.selection_before_sha256==cancellation->selection_sha256&&
                        job.context.root==cut->extent_roots.context&&job.context.owner_lock==cut->extent_roots.context_lock&&
                        job.selection.root==cut->extent_roots.selection&&job.selection.owner_lock==cut->extent_roots.selection_lock);
                    const auto remove=[&](platform::DurableFiles& volume,const platform::RecordReservationInventory& stage){
                        check_anchors();
                        const auto& path=stage.records.front().path;
                        if(volume.read(path,metadata_limit).error!=FileError::missing){
                            verify_unused_stage(volume,stage,op);
                            alive(op);io(volume.remove_file(path));
                        }
                        io(volume.sync_directory(""));
                    };
                    remove(*p.context_fs,job.context);
                    remove(*p.selection_fs,job.selection);
                    sync_absent_extents();
                }
                check_anchors();
                io(files.remove_file(detached+"/manifest.json"));
            }
            sync_absent_extents();
            io(files.sync_directory(detached));
            check_anchors();
            io(files.remove_directory(detached));
        }
        sync_absent_extents();
        io(files.sync_directory(""));
        const auto finished=read_layout();
        need(std::ranges::none_of(finished.entries,[&](const auto& entry){
            return entry.name==original||entry.name==detached;
        }),StoreOutcome::recovery_required);
        return {StoreOutcome::loaded};
    }catch(Failure f){return {f.outcome,f.error};}
     catch(...){return {StoreOutcome::recovery_required,FileError::io};}
}
std::optional<RootConfigPublicationRequest> RootConfigPublisher::read_committed_job(std::string_view id,storage::FileOperation op){
    auto state=read_job_state(id,op);
    if(!state||state->phase!=RootConfigJobPhase::committed){return std::nullopt;}
    return std::move(state->request);
}
std::optional<RootConfigPublicationRequest> RootConfigPublisher::read_retained_predecessor_job(
    const RootConfigJobInventoryRow& head,const RootConfigJobInventoryRow& predecessor,storage::FileOperation op){
    auto& p=*impl_;
    try{
        alive(op);
        need(head.reservation_id!=predecessor.reservation_id&&head.observed_phase==RootConfigJobPhase::committed);
        p.check_job_root();
        auto& files=*p.jobs_fs;
        const auto checked_layout=[&]{
            const auto root=files.root_identity();io(root);
            auto entries=jobs_layout(files);
            const auto lock=std::ranges::find(entries.entries,"owner.lock",&platform::FileEntry::name);
            need(lock!=entries.entries.end()&&lock->identity.inode&&lock->identity.device==root.identity.device);
            for(const auto* row:{&head,&predecessor}){
                need(hex(row->reservation_id)&&!row->pending&&!row->retiring&&row->request&&row->retention_binding);
                const auto& binding=*row->retention_binding;
                const auto directory=job_directory(row->reservation_id,false);
                const auto entry=std::ranges::find(entries.entries,directory,&platform::FileEntry::name);
                need(binding.container==root.identity&&binding.container_lock==lock->identity&&
                    entry!=entries.entries.end()&&entry->identity==binding.reservation&&entry->identity.inode&&
                    entry->identity.device==root.identity.device&&
                    std::ranges::find(entries.entries,job_directory(row->reservation_id,true),&platform::FileEntry::name)==entries.entries.end());
            }
            return entries;
        };
        const auto entries=checked_layout();
        const auto read_bound=[&](const RootConfigJobInventoryRow& row){
            const auto directory=job_directory(row.reservation_id,false);
            platform::FileEntry manifest;
            auto observed=read_job(files,directory,op,&manifest);
            need(observed.first.id==row.reservation_id&&observed.first.request==*row.request&&
                manifest.identity==row.retention_binding->manifest&&manifest.identity.inode&&
                manifest.identity.device==row.retention_binding->container.device&&
                detail::metadata_sha256(observed.second)==row.retention_binding->manifest_sha256);
            const auto latest=files.list(directory,1);io(latest);
            need(latest.entries.size()==1&&latest.entries.front()==manifest);
            return observed;
        };
        const auto [latest,latest_bytes]=read_bound(head);
        const auto [previous,previous_bytes]=read_bound(predecessor);
        const auto current=p.load(op,RootMetadataRead::read_only);
        need(p.observe_job(current,latest,op)==RootConfigJobPhase::committed);
        need(latest.request.source_slot==previous.request.target.slot&&previous.request.source_slot==latest.request.target.slot&&
            latest.request.context_revision==previous.request.context_revision+1&&
            latest.request.selection_revision==previous.request.selection_revision+1&&
            latest.context_before_sha256==detail::metadata_sha256(previous.context_after)&&
            latest.selection_before_sha256==detail::metadata_sha256(previous.selection_after));
        const auto previous_context=storage::parse_config_install_context(previous.context_after);
        const auto previous_selection=storage::parse_config_branch_selections(previous.selection_after);
        need(previous_context.context&&previous_selection.document&&previous_context.context->slots.size()==2&&
            current.context->slots.size()==2);
        // Reapply the single-slot transition to the predecessor. This also
        // checks that the companion slot and registry identity did not change.
        const auto forward=propose({previous.context_after,previous_context.context,previous_selection.document},latest.request);
        need(!forward.context_done&&!forward.selection_done&&forward.context==current.context_raw&&
            forward.selection==current.selection->bytes());
        const auto retained=find(current.context->slots,previous.request.target.slot);
        const auto& selected=current.selection->selections().slots;
        const auto retained_selection=find(selected,previous.request.target.slot);
        need(retained!=current.context->slots.end()&&*retained==installed(previous.request.target)&&
            retained_selection!=selected.end()&&*retained_selection==previous.request.target);

        need(read_bound(head).second==latest_bytes&&read_bound(predecessor).second==previous_bytes);
        const auto final_entries=checked_layout();
        need(std::ranges::is_permutation(entries.entries,final_entries.entries));
        exact(*p.context_fs,context_file,current.context_raw);
        exact(*p.selection_fs,selection_file,current.selection->bytes());
        alive(op);
        return previous.request;
    }catch(...){return std::nullopt;}
}
std::optional<std::vector<RootConfigPublicationRequest>> RootConfigPublisher::read_committed_history(
        std::string_view unused_reservation,storage::FileOperation op){
    auto& publisher=*impl_;
    try {
        alive(op);
        need(unused_reservation.empty()||hex(unused_reservation));
        publisher.check_job_root();
        const auto current=publisher.load(op,RootMetadataRead::read_only);
        auto& files=*publisher.jobs_fs;
        const auto root=files.root_identity();io(root);
        const auto entries=jobs_layout(files);
        const auto lock=std::ranges::find(entries.entries,"owner.lock",&platform::FileEntry::name);
        need(lock!=entries.entries.end()&&lock->identity.inode&&lock->identity.device==root.identity.device);

        struct PinnedLedger { platform::FileEntry directory,manifest; detail::MetadataJob value; std::string bytes; };
        const auto pin=[&](const platform::FileEntry& directory){
            platform::FileEntry manifest;
            auto [job,bytes]=read_job(files,directory.name,op,&manifest);
            const auto children=files.list(directory.name,1);io(children);
            need(directory.name==job_directory(job.id,false)&&directory.identity.inode&&
                directory.identity.device==root.identity.device&&children.entries.size()==1&&
                children.entries.front()==manifest&&manifest.identity.inode&&manifest.identity.device==root.identity.device);
            return PinnedLedger{directory,std::move(manifest),std::move(job),std::move(bytes)};
        };
        std::vector<PinnedLedger> ledgers;
        const auto excluded=unused_reservation.empty()?std::string{}:job_directory(unused_reservation,false);
        const auto detached=excluded+std::string(retiring_suffix);
        bool omitted=false;
        for(const auto& entry:entries.entries){
            if(entry.name=="owner.lock"){continue;}
            if(!excluded.empty()&&(entry.name==excluded||entry.name==detached)){
                need(!omitted);
                omitted=true;
                continue;
            }
            ledgers.push_back(pin(entry));
        }
        std::ranges::sort(ledgers,{},[](const PinnedLedger& ledger){return ledger.value.request.context_revision;});
        if(!ledgers.empty()){
            need(publisher.observe_job(current,ledgers.back().value,op)==RootConfigJobPhase::committed);
        }
        for(std::size_t i=1;i<ledgers.size();++i){
            alive(op);
            const auto& previous=ledgers[i-1].value;
            const auto& next=ledgers[i].value;
            need(previous.request.context_revision<next.request.context_revision&&
                next.request.context_revision-previous.request.context_revision==1&&
                previous.request.selection_revision<next.request.selection_revision&&
                next.request.selection_revision-previous.request.selection_revision==1&&
                next.context_before_sha256==detail::metadata_sha256(previous.context_after)&&
                next.selection_before_sha256==detail::metadata_sha256(previous.selection_after));
            const auto context=storage::parse_config_install_context(previous.context_after);
            const auto selection=storage::parse_config_branch_selections(previous.selection_after);
            need(context.context&&selection.document&&context.context->slots.size()==2);
            const auto transition=propose({previous.context_after,context.context,selection.document},next.request);
            need(!transition.context_done&&!transition.selection_done&&transition.context==next.context_after&&
                transition.selection==next.selection_after);
        }
        std::vector<RootConfigPublicationRequest> verified;
        for(const auto& ledger:ledgers){
            alive(op);
            const auto observed=pin(ledger.directory);
            need(observed.manifest==ledger.manifest&&observed.bytes==ledger.bytes);
            verified.push_back(ledger.value.request);
        }
        const auto final_root=files.root_identity();io(final_root);
        const auto final_entries=jobs_layout(files);
        need(final_root.identity==root.identity&&std::ranges::is_permutation(entries.entries,final_entries.entries));
        exact(*publisher.context_fs,context_file,current.context_raw);
        exact(*publisher.selection_fs,selection_file,current.selection->bytes());
        alive(op);
        return verified;
    }catch(...){return std::nullopt;}
}
RootConfigReservationResult RootConfigPublisher::acquire_job(std::string_view id,const RootConfigPublicationRequest* expected,storage::FileOperation op){
    auto& p=*impl_;p.invalidate();bool committing=false;
    try{
        need(hex(id),StoreOutcome::invalid_input);alive(op);
        if(expected){validate_request(*expected);p.admit(*expected,op);}
        p.check_job_root();
        p.check_floor(op);
        const auto entries=jobs_layout(*p.jobs_fs);const auto final=job_directory(id,false),pending=job_directory(id,true);
        const auto has=[&](std::string_view name){return std::any_of(entries.entries.begin(),entries.entries.end(),[&](const auto& row){return row.name==name;});};
        const bool exists=has(final),staged=has(pending);need(!(exists&&staged),StoreOutcome::recovery_required);
        if(!exists&&!staged&&expected){
            need(std::ranges::none_of(entries.entries,[](const auto& row){return row.name.ends_with(retiring_suffix);}),
                StoreOutcome::recovery_required);
        }
        if(!expected){need(exists,staged?StoreOutcome::recovery_required:StoreOutcome::not_initialized);}
        auto active=std::make_unique<Impl::Active>();std::string manifest;
        if(exists||staged){
            auto loaded=read_job(*p.jobs_fs,exists?final:pending,op);active->record=std::move(loaded.first);manifest=std::move(loaded.second);
        }
        const auto& request=expected?*expected:active->record.request;
        if(!expected){p.admit(request,op);}
        const auto current=p.load(op);const auto proposal=propose(current,request);
        need(id!=*request.target.install_operation_id&&id!=*request.target.job_id&&id!=request.target.prepared->operation_id,StoreOutcome::invalid_input);
        if(exists||staged){
            need(active->record.id==id&&active->record.request==request);need(exists||(!proposal.context_done&&!proposal.selection_done),StoreOutcome::recovery_required);
            need(active->record.context_after==proposal.context&&active->record.selection_after==proposal.selection);
            if(!proposal.context_done){need(detail::metadata_sha256(current.context_raw)==active->record.context_before_sha256);}
            if(!proposal.selection_done){need(detail::metadata_sha256(current.selection->bytes())==active->record.selection_before_sha256);}
            auto a=job_stage(*p.context_fs,active->record.context,context_file,proposal.context,proposal.context_done,{},p.floor,op);
            auto b=job_stage(*p.selection_fs,active->record.selection,selection_file,proposal.selection,proposal.selection_done,{},p.floor,op);
            active->context=std::move(a.records);active->selection=std::move(b.records);
            io(p.jobs_fs->sync_directory(exists?final:pending));io(p.jobs_fs->sync_directory(""));alive(op);
            if(staged){committing=true;io(p.jobs_fs->publish_directory(pending,final));io(p.jobs_fs->sync_directory(""));}
        }else{
            need(!proposal.context_done&&!proposal.selection_done,StoreOutcome::recovery_required);
            need(entries.entries.size()<=detail::metadata_job_limit,StoreOutcome::capacity);
            const auto a_name="install-"+std::string(id)+".tmp",b_name="selection-"+std::string(id)+".tmp";
            const auto context_entries=layout(*p.context_fs,context_file,"install-"),selection_entries=layout(*p.selection_fs,selection_file,"selection-");
            need(std::count_if(context_entries.entries.begin(),context_entries.entries.end(),[](const auto& row){return temporary(row.name,"install-");})<static_cast<std::ptrdiff_t>(temporary_limit)&&
                std::count_if(selection_entries.entries.begin(),selection_entries.entries.end(),[](const auto& row){return temporary(row.name,"selection-");})<static_cast<std::ptrdiff_t>(temporary_limit),StoreOutcome::capacity);
            need(p.context_fs->read(a_name,metadata_limit).error==FileError::missing&&p.selection_fs->read(b_name,metadata_limit).error==FileError::missing,StoreOutcome::recovery_required);
            io(p.jobs_fs->create_directory(pending));io(p.jobs_fs->sync_directory(""));alive(op);
            const std::array a_rows{platform::FileAllocation{a_name,detail::metadata_job_record_capacity}},b_rows{platform::FileAllocation{b_name,detail::metadata_job_record_capacity}};
            auto a=p.context_fs->reserve_records(a_rows,p.floor,{admitted,&op});io(a);need(bool(a.files),StoreOutcome::unsupported);
            auto b=p.selection_fs->reserve_records(b_rows,p.floor,{admitted,&op});io(b);need(bool(b.files),StoreOutcome::unsupported);
            active->record={std::string(id),detail::metadata_sha256(current.context_raw),detail::metadata_sha256(current.selection->bytes()),proposal.context,proposal.selection,
                request,a.files->inventory(),b.files->inventory()};
            const auto encoded=detail::encode_metadata_job(active->record);need(bool(encoded),StoreOutcome::invalid_input);manifest=*encoded;
            io(p.jobs_fs->write_new(pending+"/manifest.json",manifest));io(p.jobs_fs->sync_directory(pending));io(p.jobs_fs->sync_directory(""));alive(op);
            exact(*p.context_fs,context_file,current.context_raw);exact(*p.selection_fs,selection_file,current.selection->bytes());
            need(read_job(*p.jobs_fs,pending,op).second==manifest);committing=true;io(p.jobs_fs->publish_directory(pending,final));io(p.jobs_fs->sync_directory(""));
            active->context=std::move(a.files);active->selection=std::move(b.files);
        }
        alive(op);need(read_job(*p.jobs_fs,final,op).second==manifest);exact(*p.context_fs,context_file,current.context_raw);exact(*p.selection_fs,selection_file,current.selection->bytes());
        verify_job_record(*p.context_fs,active->record.context,context_file,proposal.context,proposal.context_done,op);
        verify_job_record(*p.selection_fs,active->record.selection,selection_file,proposal.selection,proposal.selection_done,op);
        p.check_floor(op);
        auto state=std::make_shared<RootConfigReservation::State>(std::string(id),request);
        state->complete.store(proposal.context_done&&proposal.selection_done,std::memory_order_release);
        auto proof=std::shared_ptr<const RootConfigReservation>(new RootConfigReservation(std::move(state)));
        active->proof=proof;p.active=std::move(active);
        return {exists||staged?StoreOutcome::loaded:StoreOutcome::saved,{},std::move(proof)};
    }catch(const Failure& e){return {committing?StoreOutcome::commit_indeterminate:e.outcome,e.error};}
     catch(const std::bad_alloc&){return {committing?StoreOutcome::commit_indeterminate:StoreOutcome::capacity};}
     catch(...){return {committing?StoreOutcome::commit_indeterminate:StoreOutcome::recovery_required,FileError::io};}
}
RootConfigPublicationResult RootConfigPublisher::publish(const RootConfigPublicationRequest& request,storage::FileOperation op){
    auto& p=*impl_;bool publishing=false,resumed=false;
    try{
        validate_request(request);p.admit(request,op);
        const auto old=p.load(op);const auto proposed=propose(old,request);const bool context_done=proposed.context_done,selection_done=proposed.selection_done;
        resumed=context_done&&!selection_done;const auto& wanted_context=proposed.context;const auto& wanted_selection=proposed.selection;
        Stage stage_context,stage_selection;
        if(p.jobs_fs){
            need(p.active&&p.active->proof->valid(),StoreOutcome::maintenance);
            p.check_active(old,op);
            const auto& job=p.active->record;need(job.request==request&&job.context_after==wanted_context&&job.selection_after==wanted_selection);
            if(!context_done){need(detail::metadata_sha256(old.context_raw)==job.context_before_sha256);}
            if(!selection_done){need(detail::metadata_sha256(old.selection->bytes())==job.selection_before_sha256);}
            stage_context=job_stage(*p.context_fs,job.context,context_file,wanted_context,context_done,std::move(p.active->context),p.floor,op);
            stage_selection=job_stage(*p.selection_fs,job.selection,selection_file,wanted_selection,selection_done,std::move(p.active->selection),p.floor,op);
        }else{
            stage_context=reserve(*p.context_fs,context_file,"install-",wanted_context,context_done,p.floor,op);
            stage_selection=reserve(*p.selection_fs,selection_file,"selection-",wanted_selection,selection_done,p.floor,op);
        }
        write(stage_context,wanted_context,op);write(stage_selection,wanted_selection,op);
        io(p.context_fs->sync_directory(""));io(p.selection_fs->sync_directory(""));alive(op);
        verify(*p.context_fs,stage_context,stage_context.name,wanted_context,op);verify(*p.selection_fs,stage_selection,stage_selection.name,wanted_selection,op);
        exact(*p.context_fs,context_file,old.context_raw);exact(*p.selection_fs,selection_file,old.selection->bytes());
        if(p.active){p.check_floor(op);}
        if(!context_done){alive(op);verify(*p.context_fs,stage_context,stage_context.name,wanted_context,op);publishing=true;io(p.context_fs->replace_file(stage_context.name,context_file));io(p.context_fs->sync_directory(""));}
        alive(op);verify(*p.context_fs,stage_context,context_file,wanted_context,op);exact(*p.selection_fs,selection_file,old.selection->bytes());
        if(!selection_done){alive(op);verify(*p.selection_fs,stage_selection,stage_selection.name,wanted_selection,op);publishing=true;io(p.selection_fs->replace_file(stage_selection.name,selection_file));io(p.selection_fs->sync_directory(""));}
        alive(op);verify(*p.context_fs,stage_context,context_file,wanted_context,op);verify(*p.selection_fs,stage_selection,selection_file,wanted_selection,op);
        const auto actual=p.load(op);need(coherent(*actual.context,actual.selection->selections()));
        need(actual.context_raw==wanted_context&&actual.selection->bytes()==wanted_selection);
        p.check_active(actual,op);
        if(p.active){p.active->proof->state_->complete.store(true,std::memory_order_release);}
        return {context_done&&selection_done?StoreOutcome::loaded:StoreOutcome::saved,{},RootConfigPublicationPhase::complete,
            resumed,actual.context,actual.selection,p.active?p.active->proof:nullptr};
    }catch(const Failure& e){p.invalidate();return {publishing?StoreOutcome::commit_indeterminate:e.outcome,e.error,publishing||resumed?RootConfigPublicationPhase::incomplete:RootConfigPublicationPhase::unavailable,resumed};}
     catch(const std::bad_alloc&){p.invalidate();return {publishing?StoreOutcome::commit_indeterminate:StoreOutcome::capacity,{},RootConfigPublicationPhase::incomplete,resumed};}
     catch(...){p.invalidate();return {publishing?StoreOutcome::commit_indeterminate:StoreOutcome::recovery_required,FileError::io,RootConfigPublicationPhase::incomplete,resumed};}
}
} // namespace sbk::edge::update
