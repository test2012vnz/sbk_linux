#include <sbk_edge/storage/config_branch_abandonment.hpp>

#include <nlohmann/json.hpp>
#include <openssl/evp.h>
#include <algorithm>
#include <array>
#include <stdexcept>

namespace sbk::edge::storage {
namespace {
using Json=nlohmann::json;
using platform::FileError;
constexpr std::size_t maximum_closed=32;
constexpr std::size_t maximum_rows=maximum_closed+config_branch_job_limit;
constexpr std::size_t maximum_record_bytes=4096;
struct Error {StoreOutcome why;};
void require(bool value) {if(!value){throw Error{StoreOutcome::recovery_required};}}
bool hex(std::string_view text,std::size_t length) {
    return text.size()==length&&text.find_first_not_of("0123456789abcdef")==text.npos&&text.find_first_not_of('0')!=text.npos;
}
void check(const FileOperation& op) {
    const auto live=[&]{return !op.stop.stop_requested()&&std::chrono::steady_clock::now()<op.deadline;};
    if(!live()||(op.admitted&&!op.admitted(op.admission_context))||!live()){throw Error{StoreOutcome::cancelled};}
}
void io(platform::FileResult r) {
    if(!r.ok()){throw Error{r.error==FileError::limit||r.error==FileError::no_space?StoreOutcome::capacity:StoreOutcome::recovery_required};}
}
std::string sha(std::string_view bytes) {
    std::array<unsigned char,32> hash{};unsigned size{};
    require(EVP_Digest(bytes.data(),bytes.size(),hash.data(),&size,EVP_sha256(),nullptr)==1&&size==hash.size());
    std::string out;out.reserve(64);
    for(auto ch:hash){constexpr std::string_view alphabet="0123456789abcdef";out+=alphabet[ch>>4U];out+=alphabet[ch&15U];}
    return out;
}
Json node(platform::FileNodeId id){return Json::array({id.device,id.inode});}
platform::FileNodeId node(const Json& j) {
    require(j.is_array()&&j.size()==2&&j[0].is_number_unsigned()&&j[1].is_number_unsigned());
    return {j[0].get<std::uint64_t>(),j[1].get<std::uint64_t>()};
}
Json target(const BranchAbandonmentTarget& t) {
    return Json::array({node(t.container),node(t.container_lock),node(t.root),node(t.owner_lock)});
}
BranchAbandonmentTarget target(const Json& j) {
    require(j.is_array()&&j.size()==4);
    BranchAbandonmentTarget out{node(j[0]),node(j[1]),node(j[2]),node(j[3])};
    const std::array ids{out.container,out.container_lock,out.root,out.owner_lock};
    for(std::size_t i=0;i<ids.size();++i) {
        require(ids[i].inode&&ids[i].device==out.container.device&&std::count(ids.begin(),ids.end(),ids[i])==1);
    }
    return out;
}
Json identity(const BranchAbandonmentIdentity& i) {
    return Json::array({i.registry,i.operation,i.job,i.target_branch,i.plan_sha256});
}
BranchAbandonmentIdentity identity(const Json& j) {
    require(j.is_array()&&j.size()==5);
    BranchAbandonmentIdentity i{j[0].get<std::string>(),j[1].get<std::string>(),j[2].get<std::string>(),
        j[3].get<std::string>(),j[4].get<std::string>()};
    require(hex(i.registry,32)&&hex(i.operation,32)&&hex(i.job,32)&&hex(i.target_branch,32)&&hex(i.plan_sha256,64));
    return i;
}
template<std::size_t N>
std::array<platform::FileNodeId,N> nodes(const Json& list) {
    require(list.is_array()&&list.size()==N);
    std::array<platform::FileNodeId,N> result{};
    for (std::size_t i=0;i<N;++i) {
        result[i]=node(list[i]);
        require(result[i].inode&&result[i].device==result.front().device&&
            std::find(result.begin(),result.begin()+static_cast<std::ptrdiff_t>(i),result[i])==result.begin()+static_cast<std::ptrdiff_t>(i));
    }
    return result;
}
Json pre_effect(const BranchAbandonmentPreEffect& cut) {
    const auto& m=cut.metadata;
    const auto& r=cut.records;
    const auto& e=cut.extent_roots;
    return {{"metadata_id",cut.metadata_id},{"records_id",cut.records_id},{"installation_operation",cut.installation_operation},
        {"context_sha256",cut.context_sha256},{"generation",cut.generation},{"clear_source_hold",cut.clear_source_hold},
        {"metadata",Json::array({node(m.container),node(m.container_lock),node(m.reservation),node(m.manifest)})},
        {"metadata_sha256",m.manifest_sha256},
        {"extent_roots",Json::array({node(e.context),node(e.context_lock),node(e.selection),node(e.selection_lock)})},
        {"records",Json::array({node(r.container),node(r.container_lock),node(r.reservation),node(r.reservation_lock),node(r.manifest)})},
        {"record_manifest_sha256",r.manifest_sha256},{"records_sha256",r.records_sha256}};
}
BranchAbandonmentPreEffect pre_effect(const Json& j) {
    require(j.is_object()&&j.size()==12&&j.at("generation").is_number_unsigned());
    const auto m=nodes<4>(j.at("metadata"));
    const auto e=nodes<4>(j.at("extent_roots"));
    const auto r=nodes<5>(j.at("records"));
    const auto hash=[](const Json& v){
        require(v.is_array()&&v.size()==32&&std::ranges::all_of(v,[](const auto& byte){return byte.is_number_unsigned()&&byte<=255;}));
        return v.get<std::array<unsigned char,32>>();
    };
    BranchAbandonmentPreEffect cut{j.at("metadata_id").get<std::string>(),j.at("records_id").get<std::string>(),
        j.at("installation_operation").get<std::string>(),j.at("context_sha256").get<std::string>(),
        j.at("generation").get<std::uint64_t>(),j.at("clear_source_hold").get<bool>(),
        {m[0],m[1],m[2],m[3],j.at("metadata_sha256").get<std::string>()},{e[0],e[1],e[2],e[3]},
        {r[0],r[1],r[2],r[3],r[4],hash(j.at("record_manifest_sha256")),hash(j.at("records_sha256"))}};
    require(cut.generation&&hex(cut.metadata_id,32)&&hex(cut.records_id,32)&&hex(cut.installation_operation,32)&&
        cut.metadata_id!=cut.records_id&&hex(cut.context_sha256,64)&&hex(cut.metadata.manifest_sha256,64));
    return cut;
}
Json cancellation(const BranchAbandonmentRecord& r) {
    Json value={{"identity",identity(r.identity)},{"revision",r.revision},{"reset_generation",r.reset_generation},
        {"reset_epoch",r.reset_epoch},{"source_branch",r.source_branch},{"selection",r.selection_sha256},
        {"evidence",r.evidence_sha256},{"target",r.target?target(*r.target):Json(nullptr)}};
    if(r.pre_effect){value["pre_effect"]=pre_effect(*r.pre_effect);}
    return value;
}
BranchAbandonmentRecord cancellation(const Json& j) {
    require(j.is_object()&&j.size()==8+static_cast<std::size_t>(j.contains("pre_effect"))&&
        j.at("revision").is_number_unsigned()&&j.at("reset_generation").is_number_unsigned());
    BranchAbandonmentRecord r{identity(j.at("identity")),j.at("revision").get<std::uint64_t>(),
        j.at("reset_generation").get<std::uint64_t>(),j.at("reset_epoch").get<std::string>(),j.at("source_branch").get<std::string>(),
        j.at("selection").get<std::string>(),j.at("evidence").get<std::string>(),{}};
    require(r.revision&&r.reset_generation&&hex(r.reset_epoch,32)&&hex(r.source_branch,32)&&hex(r.selection_sha256,64)&&hex(r.evidence_sha256,64));
    if(!j.at("target").is_null()){r.target=target(j.at("target"));}
    if(j.contains("pre_effect")){r.pre_effect=pre_effect(j.at("pre_effect"));}
    return r;
}
struct Row {
    BranchAbandonmentIdentity identity;
    std::optional<BranchAbandonmentTarget> target;
    std::optional<BranchAbandonmentRecord> cancelled;
    bool completed{};
};
using Rows=std::vector<Row>;
std::string encode(const Rows& rows) {
    Json list=Json::array();
    for(const auto& row:rows){
        list.push_back({{"id",identity(row.identity)},{"target",row.target?target(*row.target):Json(nullptr)},
            {"cancelled",row.cancelled?cancellation(*row.cancelled):Json(nullptr)},{"completed",row.completed}});
    }
    const auto previous_effect=std::ranges::any_of(rows,[](const auto& row){return row.cancelled&&row.cancelled->pre_effect;});
    return Json{{"format","sbk.config.branch-abandonment"},{"version",previous_effect?2U:1U},{"rows",std::move(list)}}.dump();
}
bool aliases(const BranchAbandonmentIdentity& i,std::string_view operation,std::string_view job,std::string_view branch) {
    return i.operation==operation||i.job==job||i.target_branch==branch;
}
bool aliases(const Row& row,std::string_view operation,std::string_view job,std::string_view branch) {
    return aliases(row.identity,operation,job,branch)||(row.cancelled&&row.cancelled->pre_effect&&
        (row.cancelled->pre_effect->installation_operation==operation||row.cancelled->pre_effect->installation_operation==job));
}
Rows decode(std::string_view bytes) {
    const auto doc=Json::parse(bytes);
    require(doc.is_object()&&doc.size()==3&&doc.at("format")=="sbk.config.branch-abandonment"&&
        doc.at("version").is_number_unsigned()&&(doc.at("version")==1||doc.at("version")==2)&&
        doc.at("rows").is_array()&&doc.at("rows").size()<=maximum_rows);
    Rows rows;
    for(const auto& entry:doc.at("rows")){
        require(entry.is_object()&&entry.size()==4);
        Row row{identity(entry.at("id")),{}, {},entry.at("completed").get<bool>()};
        if(!entry.at("target").is_null()){row.target=target(entry.at("target"));}
        if(!entry.at("cancelled").is_null()){row.cancelled=cancellation(entry.at("cancelled"));}
        require((row.target||row.cancelled)&&(!row.completed||row.cancelled)&&
            (!row.cancelled||(row.cancelled->identity==row.identity&&row.cancelled->target==row.target))&&
            std::ranges::none_of(rows,[&](const auto& other){return aliases(other,row.identity.operation,row.identity.job,row.identity.target_branch)||
                aliases(row,other.identity.operation,other.identity.job,other.identity.target_branch)||
                (other.cancelled&&other.cancelled->pre_effect&&row.cancelled&&row.cancelled->pre_effect&&
                    other.cancelled->pre_effect->installation_operation==row.cancelled->pre_effect->installation_operation);}));
        rows.push_back(std::move(row));
    }
    require(encode(rows)==bytes);
    return rows;
}
}

struct BranchAbandonmentIndex::Impl {
    std::unique_ptr<platform::DurableFiles> files;
    struct View {Rows rows;std::string raw,staged;};
    View load(const FileOperation& op){
        check(op);io(files->check_root());const auto entries=files->list("",3);io(entries);
        View v;
        bool locked=false;
        for(const auto& e:entries.entries){
            require(!e.directory);
            if(e.name=="owner.lock"){require(e.bytes==0);locked=true;}
            else if(e.name=="index.json"){
                const auto raw=files->read(e.name,maximum_rows*maximum_record_bytes);io(raw);
                v.raw=raw.bytes;v.rows=decode(v.raw);
            }else{
                require(v.staged.empty()&&e.name.size()==71&&e.name.starts_with("b8.")&&e.name.ends_with(".tmp")&&
                    hex(std::string_view(e.name).substr(3,64),64)&&e.bytes<=maximum_rows*maximum_record_bytes);
                v.staged=e.name;
            }
        }
        require(locked);check(op);return v;
    }
    StoreOutcome write(const View& old,const Rows& rows,const FileOperation& op){
        const auto bytes=encode(rows);(void)decode(bytes);
        const auto stage="b8."+sha(old.raw+bytes)+".tmp";
        const auto actual=load(op);
        require(actual.raw==old.raw&&actual.staged==old.staged);
        if(!old.staged.empty()){
            require(old.staged==stage);
            const auto partial=files->read(stage,maximum_rows*maximum_record_bytes);io(partial);
            require(bytes.starts_with(partial.bytes));check(op);io(files->remove_file(stage));io(files->sync_directory(""));
        }
        check(op);io(files->write_new(stage,bytes));
        check(op);io(files->replace_file(stage,"index.json"));io(files->sync_directory(""));
        const auto committed=load(op);
        require(committed.raw==bytes&&committed.staged.empty());return StoreOutcome::saved;
    }
};
BranchAbandonmentIndex::BranchAbandonmentIndex(std::unique_ptr<platform::DurableFiles> fs):impl_(std::make_unique<Impl>()){
    if(!fs){throw std::invalid_argument("abandonment index");}
    impl_->files=std::move(fs);
}
BranchAbandonmentIndex::~BranchAbandonmentIndex()=default;
std::optional<BranchAbandonmentIdentity> branch_abandonment_identity(std::string_view registry,const ConfigBranchForkPlan& p) noexcept {
    try{const auto encoded=encode_config_branch_plan(p);if(!encoded||!hex(registry,32)){return {};}
        return BranchAbandonmentIdentity{std::string(registry),p.operation_id,p.job_id,p.target_branch_id,sha(*encoded)};
    }catch(...){return {};}
}
StoreOutcome BranchAbandonmentIndex::admit(std::string_view operation,std::string_view job,std::string_view branch,FileOperation op){
    try{
        const auto v=impl_->load(op);
        if(!v.staged.empty()){return StoreOutcome::maintenance;}
        if(std::ranges::any_of(v.rows,[&](const auto& row){return row.cancelled&&aliases(row,operation,job,branch);})){
            return StoreOutcome::conflict;
        }
        if(std::ranges::any_of(v.rows,[](const auto& row){return row.cancelled&&!row.completed;})){return StoreOutcome::maintenance;}
        return StoreOutcome::loaded;
    }catch(Error e){return e.why;}catch(...){return StoreOutcome::recovery_required;}
}
BranchAbandonmentRead BranchAbandonmentIndex::read(std::string_view operation,FileOperation op){
    try{
        const auto v=impl_->load(op);
        const auto row=std::ranges::find_if(v.rows,[&](const auto& r){return r.identity.operation==operation;});
        if(row==v.rows.end()||!row->cancelled){return {StoreOutcome::not_initialized,{},{}};}
        io(impl_->files->sync_directory(""));check(op);
        return {StoreOutcome::loaded,row->cancelled,row->completed};
    }catch(Error e){return {e.why,{},{}};}catch(...){return {};}
}
StoreOutcome BranchAbandonmentIndex::record_target(const ConfigBranchRegistryState& registry,
    const BranchAbandonmentIdentity& id,const BranchAbandonmentTarget& pin,FileOperation op,BranchAbandonmentTargetMode mode){
    try{
        const auto v=impl_->load(op);auto rows=v.rows;
        if(v.staged.empty()==(mode==BranchAbandonmentTargetMode::resume_staged)){return StoreOutcome::maintenance;}
        if(std::ranges::any_of(rows,[](const auto& row){return row.cancelled&&!row.completed;})){return StoreOutcome::maintenance;}
        if(registry.registry_id!=id.registry||std::ranges::none_of(registry.jobs,[&](const auto& job){
                return branch_abandonment_identity(registry.registry_id,job.plan)==id;
            })){return StoreOutcome::conflict;}
        // Rollover can remove a normally prepared job. Its former target pin
        // can be dropped once that exact operation no longer has a row.
        std::erase_if(rows,[&](const auto& row){
            return !row.cancelled&&row.identity.registry==registry.registry_id&&
                std::ranges::none_of(registry.jobs,[&](const auto& job){return job.plan.operation_id==row.identity.operation;});
        });
        const auto matching=[&](const auto& row){return aliases(row,id.operation,id.job,id.target_branch);};
        const auto existing=std::ranges::find_if(rows,matching);
        if(existing!=rows.end()){
            if(!v.staged.empty()||existing->identity!=id||existing->target!=pin||existing->cancelled){return StoreOutcome::conflict;}
            io(impl_->files->sync_directory(""));check(op);
            return StoreOutcome::loaded;
        }
        if(mode==BranchAbandonmentTargetMode::check_committed){return StoreOutcome::conflict;}
        if(rows.size()>=maximum_rows){return StoreOutcome::capacity;}
        rows.push_back({id,pin,{},false});return impl_->write(v,rows,op);
    }catch(Error e){return e.why;}catch(...){return StoreOutcome::recovery_required;}
}
StoreOutcome BranchAbandonmentIndex::cancel(BranchAbandonmentRecord record,FileOperation op){
    try{
        const auto v=impl_->load(op);auto rows=v.rows;
        const auto& id=record.identity;
        const auto matching=[&](const auto& row){return aliases(row,id.operation,id.job,id.target_branch);};
        auto existing=std::ranges::find_if(rows,matching);
        if(existing!=rows.end()&&existing->cancelled){
            io(impl_->files->sync_directory(""));check(op);
            return *existing->cancelled==record?StoreOutcome::loaded:StoreOutcome::conflict;
        }
        if(std::ranges::any_of(rows,[](const auto& row){return row.cancelled&&!row.completed;})){return StoreOutcome::maintenance;}
        if(std::ranges::count_if(rows,[](const auto& row){return row.cancelled.has_value();})>=
            static_cast<std::ptrdiff_t>(maximum_closed)){return StoreOutcome::capacity;}
        if(existing==rows.end()){
            if(rows.size()>=maximum_rows){return StoreOutcome::capacity;}
            record.target.reset();
            rows.push_back({id,{},record,false});
        }else{
            if(existing->identity!=id){return StoreOutcome::conflict;}
            record.target=existing->target;
            existing->cancelled=record;
        }
        return impl_->write(v,rows,op);
    }catch(Error e){return e.why;}catch(...){return StoreOutcome::recovery_required;}
}
StoreOutcome BranchAbandonmentIndex::finish(const BranchAbandonmentRecord& record,FileOperation op){
    try{
        const auto v=impl_->load(op);auto rows=v.rows;
        const auto row=std::ranges::find_if(rows,[&](const auto& r){return r.cancelled==record;});
        if(row==rows.end()){return StoreOutcome::conflict;}
        if(row->completed){io(impl_->files->sync_directory(""));check(op);return StoreOutcome::loaded;}
        row->completed=true;return impl_->write(v,rows,op);
    }catch(Error e){return e.why;}catch(...){return StoreOutcome::recovery_required;}
}
}  // namespace sbk::edge::storage
