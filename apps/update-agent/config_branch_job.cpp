#include "config_branch_job.hpp"
#include <nlohmann/json.hpp>
#include <openssl/evp.h>
#include <algorithm>
#include <array>
#include <limits>
#include <set>
#include <stdexcept>

namespace sbk::edge::update::detail {
namespace {
using Json=nlohmann::json;
void require(bool value){if(!value){throw std::invalid_argument("root_metadata_job");}}
bool hex(std::string_view value,std::size_t size){return value.size()==size&&value.find_first_not_of("0123456789abcdef")==value.npos;}
void exact(const Json& value,std::initializer_list<const char*> keys){require(value.is_object()&&value.size()==keys.size());for(const auto key:keys){require(value.contains(key));}}
std::uint64_t number(const Json& value){require(value.is_number_unsigned());return value.get<std::uint64_t>();}
Json node(platform::FileNodeId value){return Json{{"device",value.device},{"inode",value.inode}};}
platform::FileNodeId node(const Json& value){exact(value,{"device","inode"});return {number(value.at("device")),number(value.at("inode"))};}
Json inventory(const platform::RecordReservationInventory& value){
    Json rows=Json::array();for(const auto& row:value.records){rows.push_back(Json{{"path",row.path},{"capacity",row.capacity_bytes},{"parent",node(row.parent)},{"file",node(row.file)}});}
    return Json{{"root",node(value.root)},{"owner_lock",node(value.owner_lock)},{"records",std::move(rows)}};
}
platform::RecordReservationInventory inventory(const Json& value){
    exact(value,{"root","owner_lock","records"});require(value.at("records").is_array()&&value.at("records").size()==1);
    platform::RecordReservationInventory out{node(value.at("root")),node(value.at("owner_lock")),{}};
    for(const auto& row:value.at("records")){exact(row,{"path","capacity","parent","file"});
        out.records.push_back({row.at("path").get<std::string>(),number(row.at("capacity")),node(row.at("parent")),node(row.at("file"))});}
    return out;
}
void valid_inventory(const platform::RecordReservationInventory& value,std::string_view path){
    require(value.records.size()==1&&value.root.inode&&value.owner_lock.inode&&value.owner_lock.device==value.root.device);
    const auto& row=value.records.front();require(row.path==path&&row.capacity_bytes==metadata_job_record_capacity&&row.parent==value.root&&
        row.file.inode&&row.file.device==value.root.device&&row.file!=value.owner_lock&&row.file!=value.root);
}
void valid(const MetadataJob& value){
    require(hex(value.id,32)&&value.id.find_first_not_of('0')!=value.id.npos&&hex(value.context_before_sha256,64)&&hex(value.selection_before_sha256,64));
    const auto& request=value.request;require(request.context_revision&&request.selection_revision&&
        request.context_revision<std::numeric_limits<std::uint64_t>::max()&&request.selection_revision<std::numeric_limits<std::uint64_t>::max());
    const auto a=storage::parse_config_install_context(value.context_after);const auto b=storage::parse_config_branch_selections(value.selection_after);
    if(b.error==storage::ConfigBranchSelectionError::hash_failed){throw std::runtime_error("root_metadata_hash");}
    require(a.context&&b.document&&a.context->revision==request.context_revision+1&&b.document->selections().revision==request.selection_revision+1);
    require(storage::encode_config_install_context(*a.context)==value.context_after&&storage::encode_config_branch_selections(b.document->selections())==value.selection_after);
    const auto& slots=b.document->selections().slots;const auto target=std::find_if(slots.begin(),slots.end(),[&](const auto& row){return row.slot==request.target.slot;});
    const auto source=std::find_if(slots.begin(),slots.end(),[&](const auto& row){return row.slot==request.source_slot;});
    require(target!=slots.end()&&source!=slots.end()&&target!=source&&*target==request.target&&target->prepared&&target->install_operation_id&&target->job_id&&
        target->install_generation&&*target->install_operation_id!=target->prepared->operation_id);
    require(a.context->slots.size()==slots.size());
    for(const auto& row:a.context->slots){const auto selected=std::find_if(slots.begin(),slots.end(),[&](const auto& s){return s.slot==row.slot;});
        require(selected!=slots.end()&&row.release_sha256==selected->release_sha256&&row.generation==selected->install_generation&&
            row.operation_id==selected->install_operation_id&&row.job_id==selected->job_id);}
    valid_inventory(value.context,"install-"+value.id+".tmp");valid_inventory(value.selection,"selection-"+value.id+".tmp");
    require(value.context.root!=value.selection.root);
}
}
std::string metadata_sha256(std::string_view bytes){
    std::array<unsigned char,EVP_MAX_MD_SIZE> digest{};unsigned size=0;
    if(EVP_Digest(bytes.data(),bytes.size(),digest.data(),&size,EVP_sha256(),nullptr)!=1||size!=32){throw std::runtime_error("root_metadata_hash");}
    constexpr char digits[]="0123456789abcdef";std::string out(64,'0');
    for(std::size_t i=0;i<32;++i){out[2*i]=digits[digest[i]>>4U];out[2*i+1]=digits[digest[i]&15U];}return out;
}
std::optional<std::string> encode_metadata_job(const MetadataJob& value){
    try{valid(value);Json out{{"format","sbk.edge.root-config-reservation"},{"version",1},{"reservation_id",value.id},
        {"source_slot",value.request.source_slot},{"target_slot",value.request.target.slot},{"context_revision",value.request.context_revision},
        {"selection_revision",value.request.selection_revision},{"context_before_sha256",value.context_before_sha256},{"selection_before_sha256",value.selection_before_sha256},
        {"context_after",Json::parse(value.context_after)},{"selection_after",Json::parse(value.selection_after)},
        {"context_inventory",inventory(value.context)},{"selection_inventory",inventory(value.selection)}};
        auto bytes=out.dump()+'\n';if(bytes.size()>metadata_job_max_bytes){return {};}return bytes;
    }catch(const std::invalid_argument&){return {};}catch(const Json::exception&){return {};}
}
std::optional<MetadataJob> decode_metadata_job(std::string_view bytes){
    if(bytes.empty()||bytes.size()>metadata_job_max_bytes){return {};}
    try{std::vector<std::set<std::string>> keys;bool duplicate=false;
        const auto value=Json::parse(bytes,[&](int depth,Json::parse_event_t event,Json& parsed){
            require(depth<=16);
            if(event==Json::parse_event_t::object_start){keys.emplace_back();}
            else if(event==Json::parse_event_t::key){require(!keys.empty()&&keys.back().size()<32);if(!keys.back().insert(parsed.get<std::string>()).second){duplicate=true;}}
            else if(event==Json::parse_event_t::object_end){require(!keys.empty());keys.pop_back();}
            return true;
        });require(!duplicate);
        exact(value,{"format","version","reservation_id","source_slot","target_slot","context_revision","selection_revision",
            "context_before_sha256","selection_before_sha256","context_after","selection_after","context_inventory","selection_inventory"});
        require(value.at("format")=="sbk.edge.root-config-reservation"&&number(value.at("version"))==1);
        MetadataJob out;out.id=value.at("reservation_id").get<std::string>();out.context_before_sha256=value.at("context_before_sha256").get<std::string>();
        out.selection_before_sha256=value.at("selection_before_sha256").get<std::string>();
        const auto context=storage::parse_config_install_context(value.at("context_after").dump()+'\n');require(bool(context.context));
        const auto context_bytes=storage::encode_config_install_context(*context.context);require(bool(context_bytes));out.context_after=*context_bytes;
        out.request.source_slot=value.at("source_slot").get<std::string>();out.request.context_revision=number(value.at("context_revision"));out.request.selection_revision=number(value.at("selection_revision"));
        const auto selected=storage::parse_config_branch_selections(value.at("selection_after").dump()+'\n');
        if(selected.error==storage::ConfigBranchSelectionError::hash_failed){throw std::runtime_error("root_metadata_hash");}require(bool(selected.document));
        const auto selection_bytes=storage::encode_config_branch_selections(selected.document->selections());require(bool(selection_bytes));out.selection_after=*selection_bytes;
        const auto slot=value.at("target_slot").get<std::string>();const auto& rows=selected.document->selections().slots;
        const auto target=std::find_if(rows.begin(),rows.end(),[&](const auto& row){return row.slot==slot;});require(target!=rows.end());out.request.target=*target;
        out.context=inventory(value.at("context_inventory"));out.selection=inventory(value.at("selection_inventory"));valid(out);return out;
    }catch(const std::invalid_argument&){return {};}catch(const Json::exception&){return {};}
}
} // namespace sbk::edge::update::detail
