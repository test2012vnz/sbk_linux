#include <sbk_edge/update/config_branch_publication.hpp>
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
    if(!capacity){auto resumed=fs.resume_unused_records(identity,floor,{admitted,&op});io(resumed);need(bool(resumed.files),StoreOutcome::unsupported);capacity=std::move(resumed.files);}
    out.records=std::move(capacity);return out;
}
void verify_job_record(platform::DurableFiles& fs,const platform::RecordReservationInventory& identity,std::string_view main,
    std::string_view wanted,bool done,const storage::FileOperation& op){
    need(identity.records.size()==1,StoreOutcome::recovery_required);const auto& row=identity.records.front();
    const std::string name=done?std::string(main):row.path;const auto actual=fs.read(name,metadata_limit);io(actual);
    if(done){need(fs.read(row.path,metadata_limit).error==FileError::missing,StoreOutcome::recovery_required);need(actual.bytes==wanted);}
    else{need(actual.bytes==wanted||actual.bytes==std::string(static_cast<std::size_t>(row.capacity_bytes),'\0'),StoreOutcome::recovery_required);}
    io(fs.verify_reserved_record(identity,row.path,name,{actual.bytes.data(),actual.bytes.size()},{admitted,&op}));alive(op);
}
std::string job_directory(std::string_view id,bool pending){return "reservation-"+std::string(id)+(pending?".next":"");}
platform::FileEntries jobs_layout(platform::DurableFiles& fs){
    io(fs.check_root());auto entries=fs.list("",detail::metadata_job_limit+1);io(entries);
    for(const auto& row:entries.entries){if(row.name=="owner.lock"){need(!row.directory&&row.bytes==0,StoreOutcome::recovery_required);continue;}
        auto name=std::string_view(row.name);if(name.ends_with(".next")){name.remove_suffix(5);}
        need(row.directory&&name.starts_with("reservation-")&&hex(name.substr(12)),StoreOutcome::recovery_required);
    }return entries;
}
std::pair<detail::MetadataJob,std::string> read_job(platform::DurableFiles& fs,std::string_view directory,const storage::FileOperation& op){
    alive(op);const auto entries=fs.list(directory,1);io(entries);need(entries.entries.size()==1&&entries.entries[0].name=="manifest.json"&&
        !entries.entries[0].directory&&entries.entries[0].bytes<=detail::metadata_job_max_bytes,StoreOutcome::recovery_required);
    const auto raw=fs.read(std::string(directory)+"/manifest.json",detail::metadata_job_max_bytes);io(raw);
    const auto parsed=detail::decode_metadata_job(raw.bytes);need(bool(parsed),StoreOutcome::recovery_required);
    need(detail::encode_metadata_job(*parsed)==raw.bytes,StoreOutcome::recovery_required);alive(op);return {*parsed,raw.bytes};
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
    std::unique_ptr<platform::DurableFiles> context_fs,selection_fs,jobs_fs;
    struct Active {
        detail::MetadataJob record;
        std::unique_ptr<platform::ReservedRecords> context,selection;
        std::shared_ptr<RootConfigReservation::State> state;
    };
    std::unique_ptr<Active> active;
    void invalidate(){if(active){active->state->live.store(false,std::memory_order_release);active.reset();}}
    void check_active(const Current& current,const storage::FileOperation& op){
        if(!jobs_fs||!active){return;}need(active->state->live.load(std::memory_order_acquire),StoreOutcome::maintenance);
        const auto& job=active->record;const auto loaded=read_job(*jobs_fs,job_directory(job.id,false),op);
        need(detail::encode_metadata_job(job)==loaded.second,StoreOutcome::recovery_required);const auto wanted=propose(current,job.request);
        need(wanted.context==job.context_after&&wanted.selection==job.selection_after);
        if(!wanted.context_done){need(detail::metadata_sha256(current.context_raw)==job.context_before_sha256);}
        if(!wanted.selection_done){need(detail::metadata_sha256(current.selection->bytes())==job.selection_before_sha256);}
        verify_job_record(*context_fs,job.context,context_file,wanted.context,wanted.context_done,op);
        verify_job_record(*selection_fs,job.selection,selection_file,wanted.selection,wanted.selection_done,op);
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
    std::unique_ptr<platform::DurableFiles> jobs,std::uint64_t floor):RootConfigPublisher(std::move(context),std::move(selection),floor){
    if(!jobs){throw std::invalid_argument("root_config_job_options");}impl_->jobs_fs=std::move(jobs);
}
RootConfigPublisher::~RootConfigPublisher(){impl_->invalidate();}
RootConfigPublicationResult RootConfigPublisher::inspect(storage::FileOperation op,RootMetadataRead mode){
    try{const auto current=impl_->load(op,mode);impl_->check_active(current,op);const bool complete=coherent(*current.context,current.selection->selections());
        return {complete?StoreOutcome::loaded:StoreOutcome::maintenance,{},complete?RootConfigPublicationPhase::complete:RootConfigPublicationPhase::incomplete,false,current.context,current.selection};
    }catch(const Failure& e){impl_->invalidate();return {e.outcome,e.error};}catch(const std::bad_alloc&){impl_->invalidate();return {StoreOutcome::capacity};}catch(...){impl_->invalidate();return {StoreOutcome::recovery_required,FileError::io};}
}
RootConfigReservationResult RootConfigPublisher::reserve_job(std::string_view id,const RootConfigPublicationRequest& request,storage::FileOperation op){
    auto& p=*impl_;p.invalidate();bool committing=false;
    try{
        need(bool(p.jobs_fs),StoreOutcome::unsupported);need(hex(id),StoreOutcome::invalid_input);validate_request(request);alive(op);
        const auto current=p.load(op);const auto proposal=propose(current,request);
        need(id!=*request.target.install_operation_id&&id!=*request.target.job_id&&id!=request.target.prepared->operation_id,StoreOutcome::invalid_input);
        const auto jobs_id=p.jobs_fs->root_identity(),context_id=p.context_fs->root_identity(),selection_id=p.selection_fs->root_identity();
        io(jobs_id);io(context_id);io(selection_id);need(jobs_id.identity!=context_id.identity&&jobs_id.identity!=selection_id.identity,StoreOutcome::invalid_input);
        const auto entries=jobs_layout(*p.jobs_fs);const auto final=job_directory(id,false),pending=job_directory(id,true);
        const auto has=[&](std::string_view name){return std::any_of(entries.entries.begin(),entries.entries.end(),[&](const auto& row){return row.name==name;});};
        const bool exists=has(final),staged=has(pending);need(!(exists&&staged),StoreOutcome::recovery_required);
        auto active=std::make_unique<Impl::Active>();std::string manifest;
        if(exists||staged){
            auto loaded=read_job(*p.jobs_fs,exists?final:pending,op);active->record=std::move(loaded.first);manifest=std::move(loaded.second);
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
        active->state=std::make_shared<RootConfigReservation::State>(std::string(id),request);
        active->state->complete.store(proposal.context_done&&proposal.selection_done,std::memory_order_release);
        auto proof=std::shared_ptr<const RootConfigReservation>(new RootConfigReservation(active->state));p.active=std::move(active);
        return {exists||staged?StoreOutcome::loaded:StoreOutcome::saved,{},std::move(proof)};
    }catch(const Failure& e){return {committing?StoreOutcome::commit_indeterminate:e.outcome,e.error};}
     catch(const std::bad_alloc&){return {committing?StoreOutcome::commit_indeterminate:StoreOutcome::capacity};}
     catch(...){return {committing?StoreOutcome::commit_indeterminate:StoreOutcome::recovery_required,FileError::io};}
}
RootConfigPublicationResult RootConfigPublisher::publish(const RootConfigPublicationRequest& request,storage::FileOperation op){
    auto& p=*impl_;bool publishing=false,resumed=false;
    try{
        validate_request(request);
        const auto old=p.load(op);const auto proposed=propose(old,request);const bool context_done=proposed.context_done,selection_done=proposed.selection_done;
        resumed=context_done&&!selection_done;const auto& wanted_context=proposed.context;const auto& wanted_selection=proposed.selection;
        Stage stage_context,stage_selection;
        if(p.jobs_fs){
            need(p.active&&p.active->state->live.load(std::memory_order_acquire),StoreOutcome::maintenance);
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
        if(!context_done){alive(op);verify(*p.context_fs,stage_context,stage_context.name,wanted_context,op);publishing=true;io(p.context_fs->replace_file(stage_context.name,context_file));io(p.context_fs->sync_directory(""));}
        alive(op);verify(*p.context_fs,stage_context,context_file,wanted_context,op);exact(*p.selection_fs,selection_file,old.selection->bytes());
        if(!selection_done){alive(op);verify(*p.selection_fs,stage_selection,stage_selection.name,wanted_selection,op);publishing=true;io(p.selection_fs->replace_file(stage_selection.name,selection_file));io(p.selection_fs->sync_directory(""));}
        alive(op);verify(*p.context_fs,stage_context,context_file,wanted_context,op);verify(*p.selection_fs,stage_selection,selection_file,wanted_selection,op);
        const auto actual=p.load(op);need(coherent(*actual.context,actual.selection->selections()));
        need(actual.context_raw==wanted_context&&actual.selection->bytes()==wanted_selection);
        p.check_active(actual,op);
        if(p.active){p.active->state->complete.store(true,std::memory_order_release);}
        return {context_done&&selection_done?StoreOutcome::loaded:StoreOutcome::saved,{},RootConfigPublicationPhase::complete,resumed,actual.context,actual.selection};
    }catch(const Failure& e){p.invalidate();return {publishing?StoreOutcome::commit_indeterminate:e.outcome,e.error,publishing||resumed?RootConfigPublicationPhase::incomplete:RootConfigPublicationPhase::unavailable,resumed};}
     catch(const std::bad_alloc&){p.invalidate();return {publishing?StoreOutcome::commit_indeterminate:StoreOutcome::capacity,{},RootConfigPublicationPhase::incomplete,resumed};}
     catch(...){p.invalidate();return {publishing?StoreOutcome::commit_indeterminate:StoreOutcome::recovery_required,FileError::io,RootConfigPublicationPhase::incomplete,resumed};}
}
} // namespace sbk::edge::update
