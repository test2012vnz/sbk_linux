#include <sbk_edge/storage/config_branch.hpp>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <charconv>
#include <cstdint>
#include <map>
#include <set>
#include <stdexcept>
#include <vector>

namespace sbk::edge::storage {
namespace {
using Json = nlohmann::json;
constexpr std::string_view format = "sbk.config.branch-plan";
void need(bool value) { if (!value) { throw std::runtime_error("invalid config branch plan"); } }
bool hex(std::string_view value, std::size_t size) {
    return value.size()==size && value.find_first_not_of('0')!=value.npos &&
        std::all_of(value.begin(),value.end(),[](char c){return (c>='0'&&c<='9')||(c>='a'&&c<='f');});
}
bool token(std::string_view value) {
    const auto alpha=[](char c){return (c>='a'&&c<='z')||(c>='0'&&c<='9');};
    return !value.empty() && value.size()<=64 && alpha(value.front()) &&
        std::all_of(value.begin(),value.end(),[&](char c){return alpha(c)||c=='.'||c=='_'||c=='-';});
}
bool version(const ConfigVersion& value) {
    return hex(value.store_id,32)&&token(value.binding_id)&&value.binding_id.find('.')==value.binding_id.npos&&
        hex(value.config_epoch,32)&&value.revision&&hex(value.generation_id,32);
}
void keys(const Json& value,std::initializer_list<std::string_view> names) {
    need(value.is_object() && value.size()==names.size());
    for (auto name:names) { need(value.contains(std::string(name))); }
}
std::string text(const Json& value,std::string_view key) {
    const auto& field=value.at(std::string(key)); need(field.is_string()); return field.get<std::string>();
}
unsigned number(const Json& value,std::string_view key,unsigned maximum) {
    const auto& field=value.at(std::string(key)); need(field.is_number_unsigned() && field<=maximum); return field.get<unsigned>();
}
std::uint64_t revision(const Json& value,std::string_view key) {
    const auto raw=text(value,key); need(!raw.empty()&&raw.size()<=20&&raw.front()!='0');
    std::uint64_t result{}; const auto parsed=std::from_chars(raw.data(),raw.data()+raw.size(),result);
    need(parsed.ec==std::errc{}&&parsed.ptr==raw.data()+raw.size()&&result); return result;
}
Json encoded_version(const ConfigVersion& value) {
    return {{"store_id",value.store_id},{"binding_id",value.binding_id},{"config_epoch",value.config_epoch},
        {"revision",std::to_string(value.revision)},{"generation_id",value.generation_id}};
}
ConfigVersion decoded_version(const Json& value) {
    keys(value,{"store_id","binding_id","config_epoch","revision","generation_id"});
    return {text(value,"store_id"),text(value,"binding_id"),text(value,"config_epoch"),revision(value,"revision"),text(value,"generation_id")};
}
Json parse(std::string_view raw) {
    need(!raw.empty() && raw.size()<=config_branch_plan_max_bytes);
    need(raw.find('\0')==raw.npos && !raw.starts_with("\xef\xbb\xbf"));
    std::vector<std::set<std::string>> stack;
    const auto callback=[&](int depth,Json::parse_event_t event,Json& value){
        need(depth<=8);
        if (event==Json::parse_event_t::object_start) { stack.emplace_back(); }
        if (event==Json::parse_event_t::key) { need(!stack.empty()&&stack.back().insert(value.get<std::string>()).second); }
        if (event==Json::parse_event_t::object_end) { need(!stack.empty()); stack.pop_back(); }
        return true;
    };
    return Json::parse(raw.begin(),raw.end(),callback);
}
}  // namespace

bool valid_config_branch_plan(const ConfigBranchForkPlan& value) noexcept {
    try {
        if (!hex(value.operation_id,32)||!hex(value.job_id,32)||!token(value.owner_id)||!token(value.migration_id)||
            !hex(value.target_release_sha256,64)||!hex(value.source_branch_id,32)||!version(value.expected_source)||
            !hex(value.source_inventory_sha256,64)||value.source_store_format<1||value.source_store_format>3||
            (value.source_store_format==3)!=value.completed_reset.has_value()||!hex(value.target_branch_id,32)||
            value.target_branch_id==value.source_branch_id||!hex(value.target_store_id,32)||
            value.target_store_id==value.expected_source.store_id||!hex(value.target_config_epoch,32)||
            value.target_config_epoch==value.expected_source.config_epoch||value.bindings.empty()||
            value.bindings.size()>config_branch_binding_limit) { return false; }
        if (value.completed_reset && (value.completed_reset->protocol!=1||!hex(value.completed_reset->operation_id,32)||
                                     !hex(value.completed_reset->record_sha256,64))) { return false; }
        std::set<std::string_view> bindings,source_ids,target_ids; bool active=false;
        std::map<std::string_view,const ConfigBranchBindingFork*> parents;
        for (const auto& row:value.bindings) {
            if (!token(row.binding_id)||row.binding_id.find('.')!=row.binding_id.npos||
                !bindings.insert(row.binding_id).second||!row.source_revision||
                !hex(row.source_generation_id,32)||!hex(row.target_generation_id,32)||
                !target_ids.insert(row.target_generation_id).second||!hex(row.hardware_sha256,64)||!hex(row.content_sha256,64)) { return false; }
            source_ids.insert(row.source_generation_id);
            const auto [parent,inserted]=parents.emplace(row.source_generation_id,&row);
            if (!inserted && (parent->second->source_revision!=row.source_revision||
                parent->second->hardware_sha256!=row.hardware_sha256||parent->second->content_sha256!=row.content_sha256)) { return false; }
            if (row.binding_id==value.expected_source.binding_id) {
                if (row.source_revision!=value.expected_source.revision||row.source_generation_id!=value.expected_source.generation_id) { return false; }
                active=true;
            }
        }
        return active && std::none_of(target_ids.begin(),target_ids.end(),[&](auto id){return source_ids.contains(id);});
    } catch (...) { return false; }
}

std::optional<std::string> encode_config_branch_plan(const ConfigBranchForkPlan& value) noexcept {
    try {
        if (!valid_config_branch_plan(value)) { return {}; }
        Json reset=nullptr;
        if (value.completed_reset) { reset={{"operation_id",value.completed_reset->operation_id},
            {"record_sha256",value.completed_reset->record_sha256},{"protocol",value.completed_reset->protocol}}; }
        Json bindings=Json::array(); std::vector<const ConfigBranchBindingFork*> ordered;
        for (const auto& row:value.bindings) { ordered.push_back(&row); }
        std::sort(ordered.begin(),ordered.end(),[](auto a,auto b){return a->binding_id<b->binding_id;});
        for (const auto* row:ordered) {
            bindings.push_back({{"binding_id",row->binding_id},{"source_revision",std::to_string(row->source_revision)},
                {"source_generation_id",row->source_generation_id},{"target_generation_id",row->target_generation_id},
                {"hardware_sha256",row->hardware_sha256},{"content_sha256",row->content_sha256}});
        }
        Json out{{"format",format},{"format_version",1},{"operation_id",value.operation_id},{"job_id",value.job_id},
            {"owner_id",value.owner_id},{"migration_id",value.migration_id},{"target_release_sha256",value.target_release_sha256},
            {"source",{{"branch_id",value.source_branch_id},{"expected",encoded_version(value.expected_source)},
                {"inventory_sha256",value.source_inventory_sha256},{"store_format",value.source_store_format},{"completed_reset",reset}}},
            {"target",{{"branch_id",value.target_branch_id},{"store_id",value.target_store_id},{"config_epoch",value.target_config_epoch}}},
            {"bindings",std::move(bindings)}};
        auto raw=out.dump()+'\n'; if (raw.size()>config_branch_plan_max_bytes) { return {}; } return raw;
    } catch (...) { return {}; }
}

std::optional<ConfigBranchForkPlan> decode_config_branch_plan(std::string_view raw) noexcept {
    try {
        const auto value=parse(raw);
        keys(value,{"format","format_version","operation_id","job_id","owner_id","migration_id","target_release_sha256","source","target","bindings"});
        need(text(value,"format")==format&&number(value,"format_version",1)==1);
        const auto& source=value.at("source"); const auto& target=value.at("target"); const auto& bindings=value.at("bindings");
        keys(source,{"branch_id","expected","inventory_sha256","store_format","completed_reset"}); keys(target,{"branch_id","store_id","config_epoch"});
        need(bindings.is_array()&&!bindings.empty()&&bindings.size()<=config_branch_binding_limit);
        ConfigBranchForkPlan out;
        out.operation_id=text(value,"operation_id"); out.job_id=text(value,"job_id"); out.owner_id=text(value,"owner_id");
        out.migration_id=text(value,"migration_id"); out.target_release_sha256=text(value,"target_release_sha256");
        out.source_branch_id=text(source,"branch_id"); out.expected_source=decoded_version(source.at("expected"));
        out.source_inventory_sha256=text(source,"inventory_sha256"); out.source_store_format=number(source,"store_format",3);
        const auto& reset=source.at("completed_reset");
        if (!reset.is_null()) {
            keys(reset,{"operation_id","record_sha256","protocol"});
            out.completed_reset=ConfigBranchResetAnchor{text(reset,"operation_id"),text(reset,"record_sha256"),number(reset,"protocol",1)};
        }
        out.target_branch_id=text(target,"branch_id"); out.target_store_id=text(target,"store_id"); out.target_config_epoch=text(target,"config_epoch");
        for (const auto& row:bindings) {
            keys(row,{"binding_id","source_revision","source_generation_id","target_generation_id","hardware_sha256","content_sha256"});
            out.bindings.push_back({text(row,"binding_id"),revision(row,"source_revision"),text(row,"source_generation_id"),
                text(row,"target_generation_id"),text(row,"hardware_sha256"),text(row,"content_sha256")});
        }
        if (!valid_config_branch_plan(out)) { return {}; } return out;
    } catch (...) { return {}; }
}

std::optional<ConfigVersion> config_branch_target_version(const ConfigBranchForkPlan& value,std::string_view binding) noexcept {
    try {
        if (!valid_config_branch_plan(value)) { return {}; }
        const auto row=std::find_if(value.bindings.begin(),value.bindings.end(),[&](const auto& item){return item.binding_id==binding;});
        if (row==value.bindings.end()) { return {}; }
        return ConfigVersion{value.target_store_id,row->binding_id,value.target_config_epoch,1,row->target_generation_id};
    } catch (...) { return {}; }
}
}  // namespace sbk::edge::storage
