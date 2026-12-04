#include <sbk_edge/storage/config_branch_selection.hpp>
#include <nlohmann/json.hpp>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <algorithm>
#include <array>
#include <charconv>
#include <limits>
#include <set>
#include <stdexcept>

namespace sbk::edge::storage {
namespace {
using J=nlohmann::json;using platform::FileError;
struct Invalid {};
struct Failure {StoreOutcome outcome;FileError error{FileError::none};};
void need(bool v){if(!v){throw Invalid{};}}
bool hex(std::string_view s,std::size_t n){return s.size()==n && s.find_first_not_of('0')!=s.npos && s.find_first_not_of("0123456789abcdef")==s.npos;}
bool token(std::string_view s,bool binding=false){
    const auto alpha=[&](char c){return(c>='a'&&c<='z')||(!binding&&c>='A'&&c<='Z')||(c>='0'&&c<='9');};
    return !s.empty()&&s.size()<=64&&alpha(s.front())&&std::all_of(s.begin(),s.end(),[&](char c){return alpha(c)||c=='_'||c=='-'||(!binding&&c=='.');});
}
void keys(const J& j,std::initializer_list<std::string_view> names){need(j.is_object()&&j.size()==names.size());for(auto n:names){need(j.contains(n));}}
std::string text(const J& j){need(j.is_string());return j.get<std::string>();}
std::uint64_t number(const J& j,bool zero=false){
    const auto raw=text(j);need(!raw.empty()&&raw.size()<=20&&(raw=="0"||raw.front()!='0'));std::uint64_t value{};
    const auto p=std::from_chars(raw.data(),raw.data()+raw.size(),value);need(p.ec==std::errc{}&&p.ptr==raw.data()+raw.size()&&(zero||value));return value;
}
std::optional<std::string> optional_id(const J& j){if(j.is_null()){return {}; }auto value=text(j);need(hex(value,32));return value;}
J version(const ConfigVersion& v){return {{"store_id",v.store_id},{"binding_id",v.binding_id},{"config_epoch",v.config_epoch},{"revision",std::to_string(v.revision)},{"generation_id",v.generation_id}};}
ConfigVersion version(const J& j){keys(j,{"store_id","binding_id","config_epoch","revision","generation_id"});return {text(j.at("store_id")),text(j.at("binding_id")),text(j.at("config_epoch")),number(j.at("revision")),text(j.at("generation_id"))};}
void validate(const ConfigBranchSelections& s){
    need(hex(s.selection_id,32)&&hex(s.registry_id,32)&&s.revision&&!s.slots.empty()&&s.slots.size()<=config_branch_selection_slot_limit);
    std::set<std::string_view> seen;
    for(const auto& row:s.slots){const auto& v=row.initial_version;
        need(token(row.slot)&&seen.insert(row.slot).second&&hex(row.release_sha256,64)&&hex(row.branch_id,32)&&hex(row.reset_epoch,32)&&row.reset_generation);
        need(hex(v.store_id,32)&&token(v.binding_id,true)&&hex(v.config_epoch,32)&&v.revision&&hex(v.generation_id,32));
        need(row.install_operation_id.has_value()==(row.install_generation!=0)&&row.job_id.has_value()==(row.install_generation!=0));
        if(row.install_operation_id){need(hex(*row.install_operation_id,32)&&hex(*row.job_id,32));}
        if(row.prepared){need(row.install_generation&&hex(row.prepared->operation_id,32)&&hex(row.prepared->plan_sha256,64));}
    }
}
std::string hash(std::string_view s){
    std::array<unsigned char,32> bytes{};unsigned count=0;
    if(EVP_Digest(s.data(),s.size(),bytes.data(),&count,EVP_sha256(),nullptr)!=1||count!=bytes.size()){throw Failure{StoreOutcome::io_failed};}
    constexpr char digits[]="0123456789abcdef";std::string out(64,'0');for(std::size_t i=0;i<bytes.size();++i){out[2*i]=digits[bytes[i]>>4U];out[2*i+1]=digits[bytes[i]&15U];}return out;
}
J json(const ConfigBranchSelections& s){
    validate(s);auto rows=s.slots;std::sort(rows.begin(),rows.end(),[](const auto& a,const auto& b){return a.slot<b.slot;});J entries=J::array();
    for(const auto& row:rows){entries.push_back({{"slot",row.slot},{"release_sha256",row.release_sha256},{"install_generation",std::to_string(row.install_generation)},
        {"install_operation_id",row.install_operation_id?J(*row.install_operation_id):J(nullptr)},{"job_id",row.job_id?J(*row.job_id):J(nullptr)},
        {"branch_id",row.branch_id},{"reset_epoch",row.reset_epoch},{"reset_generation",std::to_string(row.reset_generation)},
        {"initial_version",version(row.initial_version)},{"prepared",row.prepared?J{{"operation_id",row.prepared->operation_id},{"plan_sha256",row.prepared->plan_sha256}}:J(nullptr)}});}
    return {{"format","sbk.config.boot-selection"},{"version",1},{"selection_id",s.selection_id},{"registry_id",s.registry_id},{"revision",std::to_string(s.revision)},{"slots",std::move(entries)}};
}
ConfigBranchSelections decode(std::string_view raw){
    need(!raw.empty()&&raw.size()<=config_branch_selection_max_bytes&&raw.find('\0')==raw.npos&&!raw.starts_with("\xef\xbb\xbf"));
    std::vector<std::set<std::string>> objects;std::size_t events=0;
    const auto j=J::parse(raw,[&](int depth,J::parse_event_t event,J& value){
        need(depth<=8&&++events<=2048);
        if(event==J::parse_event_t::object_start){objects.emplace_back();}
        if(event==J::parse_event_t::key){need(!objects.empty()&&objects.back().insert(value.get<std::string>()).second);}
        if(event==J::parse_event_t::object_end){need(!objects.empty());objects.pop_back();}return true;
    });
    keys(j,{"format","version","selection_id","registry_id","revision","slots"});
    need(j.at("format")=="sbk.config.boot-selection"&&j.at("version").is_number_unsigned()&&j.at("version")==1&&j.at("slots").is_array()&&j.at("slots").size()<=config_branch_selection_slot_limit);
    ConfigBranchSelections out{text(j.at("selection_id")),text(j.at("registry_id")),number(j.at("revision")),{}};
    for(const auto& r:j.at("slots")){keys(r,{"slot","release_sha256","install_generation","install_operation_id","job_id","branch_id","reset_epoch","reset_generation","initial_version","prepared"});
        ConfigBranchSlotSelection row{text(r.at("slot")),text(r.at("release_sha256")),number(r.at("install_generation"),true),optional_id(r.at("install_operation_id")),optional_id(r.at("job_id")),
            text(r.at("branch_id")),text(r.at("reset_epoch")),number(r.at("reset_generation")),version(r.at("initial_version")),{}};
        if(!r.at("prepared").is_null()){const auto& p=r.at("prepared");keys(p,{"operation_id","plan_sha256"});row.prepared=ConfigBranchPreparedReference{text(p.at("operation_id")),text(p.at("plan_sha256"))};}
        out.slots.push_back(std::move(row));
    }validate(out);return out;
}
void alive(const FileOperation& op){if(op.stop.stop_requested()||std::chrono::steady_clock::now()>=op.deadline||(op.admitted&&!op.admitted(op.admission_context))){throw Failure{StoreOutcome::cancelled};}}
void io(platform::FileResult r){if(!r.ok()){throw Failure{r.error==FileError::no_space||r.error==FileError::limit?StoreOutcome::capacity:r.error==FileError::unsupported?StoreOutcome::unsupported:StoreOutcome::io_failed,r.error};}}
bool temporary(std::string_view name){return name.starts_with("selection-")&&name.ends_with(".tmp")&&name.size()==46&&hex(name.substr(10,32),32);}
std::string nonce(){std::array<unsigned char,16> bytes{};if(RAND_bytes(bytes.data(),static_cast<int>(bytes.size()))!=1){throw Failure{StoreOutcome::io_failed};}
    constexpr char digits[]="0123456789abcdef";std::string out(32,'0');for(std::size_t i=0;i<bytes.size();++i){out[2*i]=digits[bytes[i]>>4U];out[2*i+1]=digits[bytes[i]&15U];}if(!hex(out,32)){throw Failure{StoreOutcome::io_failed};}return out;}
}
std::optional<std::string> encode_config_branch_selections(const ConfigBranchSelections& s) noexcept {
    try{auto raw=json(s).dump(2)+'\n';if(raw.size()>config_branch_selection_max_bytes){return {};}return raw;}catch(...){return {};}
}
ConfigBranchSelectionParse parse_config_branch_selections(std::string_view raw) noexcept {
    try{auto state=decode(raw);auto digest=hash(raw);return {std::shared_ptr<const ConfigBranchSelectionDocument>(new ConfigBranchSelectionDocument(std::move(state),std::string(raw),std::move(digest))),ConfigBranchSelectionError::none};}
    catch(const Failure&){return {{},ConfigBranchSelectionError::hash_failed};}catch(const std::bad_alloc&){return {{},ConfigBranchSelectionError::capacity};}catch(...){return {{},ConfigBranchSelectionError::invalid};}
}
struct ConfigBranchSelectionStore::Impl {
    std::unique_ptr<platform::DurableFiles> fs;std::uint64_t floor;
    std::shared_ptr<const ConfigBranchSelectionDocument> current;
    unsigned layout(){io(fs->check_root());auto rows=fs->list("",10);io(rows);unsigned temps=0;
        for(const auto& row:rows.entries){if(row.directory||(row.name!="owner.lock"&&row.name!="selection.json"&&!temporary(row.name))||row.bytes>config_branch_selection_max_bytes||(row.name=="owner.lock"&&row.bytes)){throw Failure{StoreOutcome::recovery_required};}
            if(temporary(row.name)&&++temps>8){throw Failure{StoreOutcome::capacity};}}return temps;}
    ConfigBranchSelectionResult load(FileOperation op){current.reset();try{alive(op);layout();const auto bytes=fs->read("selection.json",config_branch_selection_max_bytes);
            if(bytes.error==FileError::missing){return {StoreOutcome::not_initialized,{},{}};}io(bytes);
            auto parsed=parse_config_branch_selections(bytes.bytes);if(!parsed.document){throw Failure{parsed.error==ConfigBranchSelectionError::capacity?StoreOutcome::capacity:parsed.error==ConfigBranchSelectionError::hash_failed?StoreOutcome::io_failed:StoreOutcome::recovery_required};}
            alive(op);io(fs->sync_directory(""));alive(op);current=std::move(parsed.document);return {StoreOutcome::loaded,{},current};
        }catch(const Failure& e){return {e.outcome,e.error,{}};}catch(const std::bad_alloc&){return {StoreOutcome::capacity,{},{}};}catch(...){return {StoreOutcome::recovery_required,FileError::io,{}};}}
};
ConfigBranchSelectionStore::ConfigBranchSelectionStore(std::unique_ptr<platform::DurableFiles> fs,std::uint64_t floor):impl_(std::make_unique<Impl>()) {
    if(!fs||!floor){throw std::invalid_argument("selection_store_options");}impl_->fs=std::move(fs);impl_->floor=floor;
}
ConfigBranchSelectionStore::~ConfigBranchSelectionStore()=default;
ConfigBranchSelectionResult ConfigBranchSelectionStore::open(FileOperation op){return impl_->load(op);}
ConfigBranchSelectionResult ConfigBranchSelectionStore::commit(std::uint64_t expected,ConfigBranchSelections next,FileOperation op){
    auto& p=*impl_;bool publishing=false;try{auto old=p.load(op);if(old.outcome!=StoreOutcome::loaded&&old.outcome!=StoreOutcome::not_initialized){return old;}
        if((old.document?old.document->selections().revision:0)!=expected){return {StoreOutcome::conflict,{},old.document};}
        if(expected==std::numeric_limits<std::uint64_t>::max()){return {StoreOutcome::revision_exhausted,{},old.document};}
        if(next.revision!=expected+1||(old.document&&(next.selection_id!=old.document->selections().selection_id||next.registry_id!=old.document->selections().registry_id))){return {StoreOutcome::invalid_input,{},old.document};}
        const auto bytes=encode_config_branch_selections(next);if(!bytes){return {StoreOutcome::invalid_input,{},old.document};}
        auto parsed=parse_config_branch_selections(*bytes);if(!parsed.document){return {parsed.error==ConfigBranchSelectionError::capacity?StoreOutcome::capacity:StoreOutcome::io_failed,{},{}};}
        alive(op);const auto space=p.fs->space();io(space);if(space.available_bytes<p.floor||space.available_bytes-p.floor<bytes->size()){throw Failure{StoreOutcome::capacity,FileError::no_space};}
        if(p.layout()>=8){throw Failure{StoreOutcome::capacity};}
        const auto temp="selection-"+nonce()+".tmp";io(p.fs->write_new(temp,*bytes));alive(op);p.layout();
        const auto actual=p.fs->read("selection.json",config_branch_selection_max_bytes);
        if(old.document){io(actual);if(actual.bytes!=old.document->bytes()){p.current.reset();return {StoreOutcome::conflict,{},{}};}}
        else if(actual.error!=FileError::missing){if(!actual.ok()){io(actual);}p.current.reset();return {StoreOutcome::conflict,{},{}};}
        alive(op);publishing=true;io(p.fs->replace_file(temp,"selection.json"));alive(op);io(p.fs->sync_directory(""));alive(op);
        const auto check=p.fs->read("selection.json",config_branch_selection_max_bytes);io(check);if(check.bytes!=*bytes){throw Failure{StoreOutcome::conflict};}
        alive(op);p.current=std::move(parsed.document);return {StoreOutcome::saved,{},p.current};
    }catch(const Failure& e){p.current.reset();return {publishing?StoreOutcome::commit_indeterminate:e.outcome,e.error,{}};}
      catch(const std::bad_alloc&){p.current.reset();return {publishing?StoreOutcome::commit_indeterminate:StoreOutcome::capacity,{},{}};}
      catch(...){p.current.reset();return {publishing?StoreOutcome::commit_indeterminate:StoreOutcome::recovery_required,FileError::io,{}};}
}
} // namespace sbk::edge::storage
