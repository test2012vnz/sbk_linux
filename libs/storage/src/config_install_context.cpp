#include <sbk_edge/storage/config_install_context.hpp>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <charconv>
#include <new>
#include <set>

namespace sbk::edge::storage {
namespace {
using J=nlohmann::json;
struct Invalid {};
void need(bool condition){if(!condition){throw Invalid{};}}
bool hex(std::string_view s,std::size_t n){return s.size()==n&&s.find_first_not_of('0')!=s.npos&&s.find_first_not_of("0123456789abcdef")==s.npos;}
bool slot(std::string_view s){
    const auto alpha=[](char c){return(c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9');};
    return !s.empty()&&s.size()<=64&&alpha(s.front())&&std::all_of(s.begin(),s.end(),[&](char c){return alpha(c)||c=='_'||c=='-'||c=='.';});
}
void keys(const J& j,std::initializer_list<std::string_view> names){need(j.is_object()&&j.size()==names.size());for(auto name:names){need(j.contains(name));}}
std::string text(const J& j){need(j.is_string());return j.get<std::string>();}
std::uint64_t counter(const J& j,bool zero=false){
    const auto s=text(j);need(!s.empty()&&s.size()<=20&&(s=="0"||s.front()!='0'));std::uint64_t n{};
    const auto parsed=std::from_chars(s.data(),s.data()+s.size(),n);need(parsed.ec==std::errc{}&&parsed.ptr==s.data()+s.size()&&(zero||n));return n;
}
std::optional<std::string> id(const J& j){if(j.is_null()){return {};}auto s=text(j);need(hex(s,32));return s;}
void validate(const ConfigInstallContext& context){
    need(hex(context.context_id,32)&&context.revision&&!context.slots.empty()&&context.slots.size()<=config_install_context_slot_limit);
    std::set<std::string_view> seen;
    for(const auto& s:context.slots){
        need(slot(s.slot)&&seen.insert(s.slot).second&&hex(s.release_sha256,64)&&s.operation_id.has_value()==(s.generation!=0)&&s.job_id.has_value()==(s.generation!=0));
        if(s.operation_id){need(hex(*s.operation_id,32)&&hex(*s.job_id,32));}
    }
}
ConfigInstallContext decode(std::string_view raw){
    need(!raw.empty()&&raw.size()<=config_install_context_max_bytes&&raw.find('\0')==raw.npos&&!raw.starts_with("\xef\xbb\xbf"));
    std::vector<std::set<std::string>> objects;unsigned events=0;
    const auto value=J::parse(raw,[&](int depth,J::parse_event_t event,J& item){
        need(depth<=6&&++events<=1024);
        if(event==J::parse_event_t::object_start){objects.emplace_back();}
        if(event==J::parse_event_t::key){need(!objects.empty()&&objects.back().insert(item.get<std::string>()).second);}
        if(event==J::parse_event_t::object_end){need(!objects.empty());objects.pop_back();}return true;
    });
    keys(value,{"format","version","context_id","revision","slots"});
    need(value.at("format")=="sbk.update.committed-install-context"&&value.at("version").is_number_unsigned()&&value.at("version")==1);
    ConfigInstallContext out{text(value.at("context_id")),counter(value.at("revision")),{}};
    const auto& rows=value.at("slots");need(rows.is_array()&&rows.size()<=config_install_context_slot_limit);out.slots.reserve(rows.size());
    for(const auto& row:rows){
        keys(row,{"slot","release_sha256","generation","operation_id","job_id"});
        out.slots.push_back({text(row.at("slot")),text(row.at("release_sha256")),counter(row.at("generation"),true),id(row.at("operation_id")),id(row.at("job_id"))});
    }validate(out);return out;
}
}
ConfigInstallContextParse parse_config_install_context(std::string_view raw) noexcept {
    try{return {std::make_shared<const ConfigInstallContext>(decode(raw)),ConfigInstallContextError::none};}
    catch(const std::bad_alloc&){return {{},ConfigInstallContextError::capacity};}catch(...){return {{},ConfigInstallContextError::invalid};}
}
std::optional<std::string> encode_config_install_context(const ConfigInstallContext& context) noexcept {
    try {
        validate(context);auto rows=context.slots;std::sort(rows.begin(),rows.end(),[](const auto& a,const auto& b){return a.slot<b.slot;});J entries=J::array();
        for(const auto& s:rows){entries.push_back({{"slot",s.slot},{"release_sha256",s.release_sha256},{"generation",std::to_string(s.generation)},
            {"operation_id",s.operation_id?J(*s.operation_id):J(nullptr)},{"job_id",s.job_id?J(*s.job_id):J(nullptr)}});}
        auto raw=J{{"format","sbk.update.committed-install-context"},{"version",1},{"context_id",context.context_id},
            {"revision",std::to_string(context.revision)},{"slots",std::move(entries)}}.dump(2)+'\n';
        if(raw.size()>config_install_context_max_bytes){return {};}return raw;
    }catch(...){return {};}
}
} // namespace sbk::edge::storage
