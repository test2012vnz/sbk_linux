#include "config_reset_codec.hpp"
#include <nlohmann/json.hpp>
#include <openssl/evp.h>
#include <algorithm>
#include <array>
#include <charconv>
#include <set>

namespace sbk::edge::storage::reset_detail {
namespace {
using J = nlohmann::json;
[[noreturn]] void bad() { throw CodecError{}; }
bool hex(std::string_view s, std::size_t n) noexcept {
    return s.size() == n && std::all_of(s.begin(), s.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}
std::string hash(std::string_view s) {
    std::array<unsigned char, 32> bytes{}; unsigned n = 0;
    if (EVP_Digest(s.data(), s.size(), bytes.data(), &n, EVP_sha256(), nullptr) != 1 || n != bytes.size()) { bad(); }
    std::string out(64, '0'); constexpr char alphabet[] = "0123456789abcdef";
    for (std::size_t i = 0; i < bytes.size(); ++i) { out[2*i] = alphabet[bytes[i] >> 4]; out[2*i+1] = alphabet[bytes[i] & 15]; }
    return out;
}
std::string dump(const J& j) { return j.dump(2) + '\n'; }
void exact(const J& j, std::initializer_list<std::string_view> keys) {
    if (!j.is_object() || j.size() != keys.size()) { bad(); }
    for (auto k : keys) { if (!j.contains(std::string(k))) { bad(); } }
}
std::string text(const J& j, const char* k) { if (!j.at(k).is_string()) { bad(); } return j.at(k).get<std::string>(); }
std::uint64_t number(const J& j, bool zero = false) {
    if (!j.is_string()) { bad(); }
    const auto& s = j.get_ref<const std::string&>(); std::uint64_t n{};
    if (s.empty() || s.size() > 20 || (s.size() > 1 && s.front() == '0')) { bad(); }
    const auto [end, err] = std::from_chars(s.data(), s.data()+s.size(), n);
    if (err != std::errc{} || end != s.data()+s.size() || (!zero && !n)) { bad(); }
    return n;
}
J version(const ConfigVersion& v) {
    if (!valid_id(v.store_id) || !valid_name(v.binding_id, true) || !valid_id(v.config_epoch) || !v.revision || !valid_id(v.generation_id)) { bad(); }
    return {{"store_id",v.store_id},{"binding_id",v.binding_id},{"config_epoch",v.config_epoch},{"revision",std::to_string(v.revision)},{"generation_id",v.generation_id}};
}
ConfigVersion version(const J& j) {
    exact(j,{"store_id","binding_id","config_epoch","revision","generation_id"});
    ConfigVersion v{text(j,"store_id"),text(j,"binding_id"),text(j,"config_epoch"),number(j.at("revision")),text(j,"generation_id")};
    (void)version(v); return v;
}
constexpr std::array<std::string_view,5> sources{"local_cli","web","cloud","provisioner","service"};
J context(const ChangeContext& c) {
    if (!valid_change_context(c)) { bad(); }
    return {{"actor_id",c.actor_id},{"source",sources.at(static_cast<std::size_t>(c.source))},{"trace_id",c.trace_id}};
}
ChangeContext context(const J& j) {
    exact(j,{"actor_id","source","trace_id"}); const auto source=text(j,"source");
    const auto found=std::find(sources.begin(),sources.end(),source);
    if (found==sources.end()) { bad(); }
    ChangeContext c{text(j,"actor_id"),static_cast<ChangeSource>(found-sources.begin()),text(j,"trace_id")};
    (void)context(c); return c;
}
constexpr std::array<std::string_view,6> phases{"prepared","epoch_fenced","purging","factory_bound","cleaning","completed"};
J record(const ConfigResetRecord& r) {
    if (!valid_id(r.operation_id) || !valid_digest(r.request_digest) || !valid_digest(r.manifest_digest) ||
        !valid_digest(r.hardware_digest) || !valid_digest(r.defaults_digest) || !valid_digest(r.catalog_digest) ||
        !valid_digest(r.binding_digest) || r.target.store_id!=r.expected.store_id || r.target.binding_id!=r.expected.binding_id ||
        r.target.config_epoch==r.expected.config_epoch || r.target.revision!=1 || r.bindings.empty() || r.bindings.size()>reset_inventory_limit ||
        r.participants.empty() || r.participants.size()>reset_inventory_limit || static_cast<std::size_t>(r.phase)>=phases.size()) { bad(); }
    std::string previous;
    for (const auto& b:r.bindings) { if (!valid_name(b,true) || (!previous.empty() && b<=previous)) { bad(); } previous=b; }
    if (!std::binary_search(r.bindings.begin(),r.bindings.end(),r.target.binding_id) || binding_digest(r.bindings)!=r.binding_digest ||
        fingerprint(r.operation_id,r.context,r.expected)!=r.request_digest) { bad(); }
    J participants=J::array(); previous.clear(); bool has_config=false;
    for (const auto& p:r.participants) {
        if (!valid_name(p.id) || (!previous.empty() && p.id<=previous) || (p.purged && (!valid_id(p.session) || !p.sequence)) ||
            (!p.purged && (!p.session.empty() || p.sequence)) || (r.phase==ResetPhase::completed && !p.purged)) { bad(); }
        if ((r.phase >= ResetPhase::factory_bound && p.id != "config_store" && !p.purged) ||
            (r.phase >= ResetPhase::cleaning && !p.purged) ||
            (r.phase < ResetPhase::cleaning && p.id == "config_store" && p.purged)) { bad(); }
        previous=p.id; has_config=has_config || p.id=="config_store";
        participants.push_back({{"id",p.id},{"purged",p.purged},{"session",p.session},{"sequence",std::to_string(p.sequence)}});
    }
    if (!has_config) { bad(); }
    return {{"operation_id",r.operation_id},{"request_digest",r.request_digest},{"change_context",context(r.context)},
        {"expected",version(r.expected)},{"target",version(r.target)},{"manifest_sha256",r.manifest_digest},
        {"hardware_sha256",r.hardware_digest},{"defaults_sha256",r.defaults_digest},{"catalog_sha256",r.catalog_digest},
        {"bindings_sha256",r.binding_digest},{"bindings",r.bindings},{"participants",participants},{"phase",phases.at(static_cast<std::size_t>(r.phase))}};
}
ConfigResetRecord record(const J& j) {
    exact(j,{"operation_id","request_digest","change_context","expected","target","manifest_sha256","hardware_sha256","defaults_sha256","catalog_sha256","bindings_sha256","bindings","participants","phase"});
    ConfigResetRecord r;
    r.operation_id=text(j,"operation_id");r.request_digest=text(j,"request_digest");r.context=context(j.at("change_context"));
    r.expected=version(j.at("expected"));r.target=version(j.at("target"));r.manifest_digest=text(j,"manifest_sha256");
    r.hardware_digest=text(j,"hardware_sha256");r.defaults_digest=text(j,"defaults_sha256");r.catalog_digest=text(j,"catalog_sha256");r.binding_digest=text(j,"bindings_sha256");
    if (!j.at("bindings").is_array() || j.at("bindings").size()>reset_inventory_limit || !j.at("participants").is_array() || j.at("participants").size()>reset_inventory_limit) { bad(); }
    for (const auto& b:j.at("bindings")) { if (!b.is_string()) { bad(); } r.bindings.push_back(b.get<std::string>()); }
    for (const auto& p:j.at("participants")) {
        exact(p,{"id","purged","session","sequence"}); if (!p.at("purged").is_boolean()) { bad(); }
        r.participants.push_back({text(p,"id"),p.at("purged").get<bool>(),text(p,"session"),number(p.at("sequence"),true)});
    }
    const auto phase=text(j,"phase");const auto found=std::find(phases.begin(),phases.end(),phase);
    if (found==phases.end()) { bad(); } r.phase=static_cast<ResetPhase>(found-phases.begin()); (void)record(r); return r;
}
J payload(const ConfigResetState& s) {
    if (!s.pending && !s.completed) { bad(); }
    if ((s.completed && s.completed->phase!=ResetPhase::completed) || (s.pending && s.pending->phase==ResetPhase::completed)) { bad(); }
    if (s.pending && s.completed && (s.pending->expected.store_id!=s.completed->target.store_id ||
        s.pending->expected.config_epoch!=s.completed->target.config_epoch || s.pending->operation_id==s.completed->operation_id)) { bad(); }
    return {{"completed",s.completed?record(*s.completed):J(nullptr)},{"pending",s.pending?record(*s.pending):J(nullptr)}};
}
}
bool valid_id(std::string_view s) noexcept { return hex(s,32) && s.find_first_not_of('0')!=s.npos; }
bool valid_digest(std::string_view s) noexcept { return hex(s,64); }
bool valid_name(std::string_view s,bool binding) noexcept {
    if (s.empty() || s.size()>(binding?64U:48U) || !((s.front()>='a' && s.front()<='z') || (s.front()>='0' && s.front()<='9'))) { return false; }
    return std::all_of(s.begin(),s.end(),[&](char c) { return (c>='a' && c<='z') || (c>='0' && c<='9') || c=='_' || c=='-' || (!binding && c=='.'); });
}
std::string fingerprint(std::string_view operation,const ChangeContext& c,const ConfigVersion& expected) {
    if (!valid_id(operation)) { bad(); }
    return hash(dump(J{{"action","factory_reset"},{"operation_id",operation},{"change_context",context(c)},{"expected",version(expected)}}));
}
std::string binding_digest(const std::vector<std::string>& bindings) { return hash(dump(J(bindings))); }
std::string encode(const ConfigResetState& s) {
    const auto p=payload(s);
    auto out=dump(J{{"format","sbk.config.reset"},{"format_version",1},{"state_sha256",hash(dump(p))},{"state",p}});
    if (out.size()>reset_record_bytes) { bad(); } return out;
}
ConfigResetState decode(std::string_view bytes) {
    if (bytes.size()>reset_record_bytes || bytes.find('\0') != bytes.npos) { bad(); }
    try {
        std::vector<std::set<std::string>> keys;std::size_t events=0;
        auto callback=[&](int depth,J::parse_event_t e,J& v) {
            if (depth>12 || ++events>4096 || (v.is_string() && v.get_ref<const std::string&>().size()>256)) { bad(); }
            if (e==J::parse_event_t::object_start) { keys.emplace_back(); }
            if (e==J::parse_event_t::key && (keys.empty() || !keys.back().insert(v.get<std::string>()).second)) { bad(); }
            if (e==J::parse_event_t::object_end) { keys.pop_back(); } return true;
        };
        const auto j=J::parse(bytes.begin(),bytes.end(),callback);
        if (!j.is_object() || !j.contains("format") || !j.contains("format_version") || text(j,"format")!="sbk.config.reset" || !j.at("format_version").is_number_unsigned()) { bad(); }
        if (j.at("format_version")!=1) { throw CodecError{true}; }
        exact(j,{"format","format_version","state_sha256","state"}); const auto& p=j.at("state");exact(p,{"completed","pending"});
        if (text(j,"state_sha256")!=hash(dump(p))) { bad(); }
        ConfigResetState s;
        if (!p.at("completed").is_null()) { s.completed=record(p.at("completed")); }
        if (!p.at("pending").is_null()) { s.pending=record(p.at("pending")); }
        (void)payload(s); return s;
    } catch (const J::exception&) { bad(); }
}
}  // namespace sbk::edge::storage::reset_detail
