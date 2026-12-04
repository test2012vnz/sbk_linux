#pragma once
#include "rauc_reader_source.hpp"
#include <climits>
#include <initializer_list>
#include <limits>
#include <linux/memfd.h>

namespace sbk::edge::candidate_reader_wire {
namespace source=root_reader_source;
namespace record=boot_effect_record;
using namespace boot_effect_lab;
inline constexpr std::size_t capacity=4096;
inline constexpr std::int64_t lifetime_ms=90000;
inline bool selector(std::string_view text) { return text=="valid" || text=="badca" || text=="tampered" || text=="missing" || text=="binding" || text=="unsupported" || text=="legacy"; }
inline bool scoped(const Json& value) { return record::integer(value.at("version"),2)==2; }
inline void fields(const Json& value,std::initializer_list<const char*> base,bool generation,
                   std::initializer_list<const char*> generation_extra={}) {
    if (!generation) { record::exact(value,base); return; }
    need(value.is_object() && value.size()==base.size()+1+generation_extra.size() && value.contains("transaction"),"candidate generation fields");
    for (const auto* key:base) { need(value.contains(key),"candidate base field"); }
    for (const auto* key:generation_extra) { need(value.contains(key),"candidate generation field"); }
}
inline void transaction(const Json& value) {
    record::exact(value,{"generation","job","release_sha256","source_slot","target_slot","target_before_sha256","inventory_sha256"});
    const auto& from=value.at("source_slot"); const auto& to=value.at("target_slot");
    need((from=="A" || from=="B") && (to=="A" || to=="B") && from!=to &&
         record::integer(value.at("generation"),std::numeric_limits<std::uint32_t>::max())>0 &&
         record::hex(value.at("job").get<std::string>(),32),"candidate transaction roles and job");
    for (const auto* key:{"release_sha256","target_before_sha256","inventory_sha256"}) {
        need(record::hex(value.at(key).get<std::string>(),64),"candidate transaction digest");
    }
}
inline void request(const Json& value) {
    const auto version=record::integer(value.at("version"),2);
    fields(value,{"format","version","operation","selector","boot","policy_sha256","active_sha256","bundle_sha256","bundle_bytes","issued_monotonic_ms","issued_boottime_ms","deadline_ms"},version==2);
    need(value.at("format")=="sbk.edge.qemu.candidate-reader-request" && version>=1 &&
        record::hex(value.at("operation").get<std::string>(),32) && selector(value.at("selector").get<std::string>()) && record::uuid(value.at("boot").get<std::string>()),"candidate request identity");
    if (version==2) {
        need(value.at("selector")=="valid","candidate generation selector");
        transaction(value.at("transaction"));
    }
    for (const auto* key:{"policy_sha256","active_sha256","bundle_sha256"}) { need(record::hex(value.at(key).get<std::string>(),64),"candidate request digest"); }
    need(record::integer(value.at("bundle_bytes"),256*1024*1024)>4096,"candidate bundle bounds");
    const auto issued=record::integer(value.at("issued_monotonic_ms"),INT64_MAX/4), boot=record::integer(value.at("issued_boottime_ms"),INT64_MAX/4);
    need(boot>=issued && record::integer(value.at("deadline_ms"),INT64_MAX/4)==issued+lifetime_ms,"candidate request deadline");
}
inline void live(const Json& value,Clock& clock) {
    const auto now=clock.now(); need(now.has_value(),"candidate live clock");
    const auto issued=value.at("issued_monotonic_ms").get<std::int64_t>(), boot=value.at("issued_boottime_ms").get<std::int64_t>();
    const auto drift=(now->boottime_ms-boot)-(now->monotonic_ms-issued);
    need(now->monotonic_ms>=issued && now->monotonic_ms<value.at("deadline_ms").get<std::int64_t>() && drift>=-5 && drift<=5,"candidate original window expired");
}
inline Fd sealed_request(const Json& value) {
    request(value); const auto bytes=value.dump(); need(bytes.size()<=capacity,"candidate request cap");
    Fd fd(::memfd_create("sbk-candidate-request",MFD_CLOEXEC|MFD_ALLOW_SEALING)); need(fd.get()>=0 && !::fchmod(fd.get(),0600),"candidate request memfd");
    write_all(fd.get(),bytes); need(!::fcntl(fd.get(),F_ADD_SEALS,F_SEAL_WRITE|F_SEAL_GROW|F_SEAL_SHRINK|F_SEAL_SEAL),"candidate request seal"); return fd;
}
inline Fd reply() {
    Fd fd(::memfd_create("sbk-candidate-reply",MFD_CLOEXEC|MFD_ALLOW_SEALING));
    need(fd.get()>=0 && !::fchmod(fd.get(),0600) && !::ftruncate(fd.get(),static_cast<off_t>(capacity)) &&
        !::fcntl(fd.get(),F_ADD_SEALS,F_SEAL_GROW|F_SEAL_SHRINK),"candidate reply allocation"); return fd;
}
inline Json read_request(int fd) {
    const auto info=source::stat(fd); const int seals=::fcntl(fd,F_GET_SEALS);
    need(S_ISREG(info.st_mode) && info.st_nlink==0 && info.st_uid==::geteuid() && info.st_gid==::getegid() && (info.st_mode&07777)==0600 && info.st_size>0 && info.st_size<=static_cast<off_t>(capacity) &&
        seals>=0 && (seals&(F_SEAL_WRITE|F_SEAL_GROW|F_SEAL_SHRINK|F_SEAL_SEAL))==(F_SEAL_WRITE|F_SEAL_GROW|F_SEAL_SHRINK|F_SEAL_SEAL),"candidate request authority");
    std::string bytes(static_cast<std::size_t>(info.st_size),'\0'); need(source::read_at(fd,0,{reinterpret_cast<unsigned char*>(bytes.data()),bytes.size()}),"candidate request read");
    const auto value=source::json(bytes); request(value); return value;
}
inline void write_reply(int fd,const Json& value) {
    const auto info=source::stat(fd); need(S_ISREG(info.st_mode) && info.st_nlink==0 && info.st_uid==::geteuid() && info.st_gid==::getegid() && info.st_size==static_cast<off_t>(capacity) && (info.st_mode&07777)==0600,"candidate reply authority");
    const auto bytes=value.dump(); need(!bytes.empty() && bytes.size()<=capacity-4,"candidate reply bound");
    std::array<unsigned char,capacity> buffer{}; const auto size=static_cast<std::uint32_t>(bytes.size());
    for (unsigned i=0;i<4;++i) { buffer[i]=static_cast<unsigned char>(size>>(8U*i)); }
    std::copy(bytes.begin(),bytes.end(),buffer.begin()+4);
    need(::pwrite(fd,buffer.data(),buffer.size(),0)==static_cast<ssize_t>(buffer.size()),"candidate reply write");
}
inline Json read_reply(int fd) {
    const auto info=source::stat(fd); need(S_ISREG(info.st_mode) && info.st_nlink==0 && info.st_uid==::geteuid() && info.st_gid==::getegid() && info.st_size==static_cast<off_t>(capacity) && (info.st_mode&07777)==0600,"candidate reply read authority");
    need(!::fcntl(fd,F_ADD_SEALS,F_SEAL_WRITE|F_SEAL_SEAL),"candidate reply seal after quiescence");
    std::array<unsigned char,capacity> bytes{}; need(source::read_at(fd,0,bytes),"candidate reply read"); std::uint32_t size{};
    for (unsigned i=0;i<4;++i) { size|=static_cast<std::uint32_t>(bytes[i])<<(8U*i); }
    need(size>0 && size<=capacity-4 && std::all_of(bytes.begin()+static_cast<std::ptrdiff_t>(4+size),bytes.end(),[](unsigned char b) { return b==0; }),"candidate reply framing");
    return source::json({reinterpret_cast<const char*>(bytes.data()+4),size});
}
inline void result(const Json& value,const Json& q,pid_t child,const std::string& expected) {
    request(q);
    const bool generation=scoped(q);
    fields(value,{"format","version","operation","selector","boot","reader_pid","request_sha256","active_sha256","bundle_sha256",
        "expected_image_sha256","image_sha256","decision","stage","signature_verified","image_verified","metadata_bound","inventory_sha256",
        "current_helper_sha256","candidate_helper_sha256","current_note_sha256","candidate_note_sha256","namespace_private","mappings_restored",
        "candidate_executed","sampled_monotonic_ms","assessment","actual_writers_declared"},generation,
        {"current_install_note_sha256","candidate_install_note_sha256"});
    need(value.at("format")=="sbk.edge.qemu.candidate-reader-result" && record::integer(value.at("version"),2)==(generation ? 2 : 1) &&
        value.at("operation")==q.at("operation") && value.at("selector")==q.at("selector") && value.at("boot")==q.at("boot") &&
        record::integer(value.at("reader_pid"),INT32_MAX)==child && value.at("request_sha256")==record::sha(q.dump()) &&
        value.at("active_sha256")==q.at("active_sha256") && value.at("bundle_sha256")==q.at("bundle_sha256") &&
        value.at("expected_image_sha256")==expected,"candidate reply scope");
    if (generation) {
        transaction(value.at("transaction"));
        need(value.at("transaction")==q.at("transaction"),"candidate reply transaction scope");
    }
    for (const auto* key:{"signature_verified","image_verified","metadata_bound","namespace_private","mappings_restored","candidate_executed"}) { need(value.at(key).is_boolean(),"candidate reply flag type"); }
    need(value.at("namespace_private")==true && value.at("mappings_restored")==true && value.at("candidate_executed")==false,"candidate reply cleanup");
    const auto stage=value.at("stage").get<std::string>();
    need(stage=="bundle" || stage=="image" || stage=="reader" || stage=="inventory" || stage=="policy" || stage=="accepted","candidate reply stage");
    const bool signature=value.at("signature_verified").get<bool>(), image=value.at("image_verified").get<bool>(), metadata=value.at("metadata_bound").get<bool>();
    need(signature==(stage!="bundle") && image==(stage!="bundle" && stage!="image") &&
        metadata==(stage=="inventory" || stage=="policy" || stage=="accepted"),"candidate reply progress");
    need(value.at("decision")== (stage=="accepted" ? "compatible" : "denied"),"candidate reply decision");
    if (image) { need(value.at("image_sha256")==expected,"candidate reply actual image"); } else { need(value.at("image_sha256").is_null(),"candidate reply absent image"); }
    for (const auto* key:{"current_helper_sha256","candidate_helper_sha256","current_note_sha256","candidate_note_sha256"}) {
        need(metadata ? record::hex(value.at(key).get<std::string>(),64) : value.at(key).is_null(),"candidate reply source digests");
    }
    if (generation) {
        for (const auto* key:{"current_install_note_sha256","candidate_install_note_sha256"}) {
            const auto& note=value.at(key);
            need(note.is_null() ? stage!="accepted" : metadata && record::hex(note.get<std::string>(),64),
                 "candidate reply install note digest");
        }
    }
    if (stage=="policy" || stage=="accepted") {
        need(record::hex(value.at("inventory_sha256").get<std::string>(),64) &&
             (!generation || value.at("inventory_sha256")==q.at("transaction").at("inventory_sha256")),"candidate reply inventory");
    }
    else { need(value.at("inventory_sha256").is_null(),"candidate reply absent inventory"); }
    if (stage=="policy" || stage=="accepted") {
        const auto assessment=value.at("assessment").get<std::string>();
        need((assessment=="compatible" || assessment=="incompatible" || assessment=="unknown") && value.at("actual_writers_declared").is_boolean(),"candidate reply evaluated policy");
        need(stage!="accepted" || (assessment=="compatible" && value.at("actual_writers_declared")==true),"candidate reply accepted policy");
    } else { need(value.at("assessment")=="not_evaluated" && value.at("actual_writers_declared").is_null(),"candidate reply unevaluated policy"); }
    const auto sampled=record::integer(value.at("sampled_monotonic_ms"),INT64_MAX/4);
    need(sampled>=q.at("issued_monotonic_ms").get<std::int64_t>() && sampled<q.at("deadline_ms").get<std::int64_t>(),"candidate reply deadline");
}
} // namespace sbk::edge::candidate_reader_wire
