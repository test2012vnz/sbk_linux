#pragma once
#include "rauc_reader_source.hpp"
#include "rauc_install_policy.hpp"
#include <dirent.h>
#include <functional>
#include <map>
#include <memory>
#include <regex>
#include <set>
#include <string>
#include <vector>
#include <sys/file.h>

namespace sbk::edge::root_reader_inventory {
namespace source = root_reader_source;
namespace r = root_journal_readers;
namespace record = boot_effect_record;
using namespace boot_effect_lab;
using Files = std::map<std::string,std::string>;
using Pending = std::function<void(const Json&)>;
struct Snapshot { std::vector<r::Observed> facts; std::string sha256; std::size_t entries{}; };
inline std::string compact(std::string boot) { need(record::uuid(boot),"inventory boot"); std::erase(boot,'-'); return boot; }
inline unsigned gc_version(const Json& value) {
    record::exact(value,{"format","version","files"}); const auto version=record::integer(value.at("version"),2);
    need(value.at("format")=="sbk.edge.native-health-gc" && (version==1 || version==2),"inventory GC version");
    const auto& files=value.at("files"); need(files.is_array() && !files.empty() && files.size()<=12,"inventory GC bounds");
    std::set<std::string> seen; bool outcome{};
    for (const auto& item:files) {
        record::exact(item,{"name","sha256","boot","operation"}); const auto name=item.at("name").get<std::string>(), boot=item.at("boot").get<std::string>();
        need(seen.insert(name).second && record::hex(item.at("sha256").get<std::string>(),64) && record::uuid(boot),"inventory GC entry");
        if (item.at("operation").is_null()) { need(name=="health-admission-"+compact(boot)+".json","inventory GC admission"); }
        else {
            const auto operation=item.at("operation").get<std::string>(); need(record::hex(operation,32),"inventory GC operation");
            const auto prefix="healthy-"+operation+'-'; const bool is_outcome=name==prefix+"outcome.json";
            need(name==prefix+"intent.json" || name==prefix+"receipt.json" || (version==2 && is_outcome),"inventory GC filename"); outcome=outcome||is_outcome;
        }
    }
    need(version!=2 || outcome,"inventory GC2 must contain outcome"); return static_cast<unsigned>(version);
}
inline Snapshot classify(const Files& files,const Pending& pending={}) {
    need(files.size()<=256 && files.contains("owner.lock") && files.at("owner.lock").empty(),"inventory exact owner lock");
    Snapshot out; for (const auto id:r::formats) { out.facts.push_back({std::string(id),{}}); }
    const auto add=[&](std::size_t index,unsigned version) {
        auto& range=out.facts[index].present; if (!range) { range=r::Range{version,version}; }
        else { range->minimum=std::min(range->minimum,version); range->maximum=std::max(range->maximum,version); }
    };
    static const std::regex admission("health-admission-([0-9a-f]{32})\\.json");
    static const std::regex health("healthy-([0-9a-f]{32})-(intent|receipt|outcome)\\.json"), stage("healthy-([0-9a-f]{32})-outcome\\.next");
    static const std::regex legacy("(rauc|recovery)-([0-9a-f]{32})-(intent|receipt)\\.json");
    Json digest=Json::array();
    for (const auto& [name,bytes]:files) {
        need(name.size()<=128 && bytes.size()<=4096,"inventory file bound"); digest.push_back(Json{{"name",name},{"sha256",record::sha(bytes)}});
        if (name=="owner.lock") { continue; }
        if (name=="signed-install-receipt.json") {
            const auto receipt=rauc_install_lab::receipt(bytes); need(receipt.has_value(),"inventory signed receipt"); add(5,receipt->at("version").get<unsigned>()); continue;
        }
        if (name=="health-gc.json" || name=="health-gc.next.json") {
            need(!(files.contains("health-gc.json") && files.contains("health-gc.next.json")),"inventory conflicting GC");
            add(3,gc_version(source::json(bytes))); continue; // Unknown partial GC origin is not absence.
        }
        std::smatch match;
        if (std::regex_match(name,match,admission)) {
            const auto value=source::json(bytes); record::exact(value,{"format","version","native_sha256","admission"});
            need(value.at("format")==std::string(r::formats[0]) && record::integer(value.at("version"),1)==1 && record::hex(value.at("native_sha256").get<std::string>(),64),"inventory admission");
            const auto raw=value.at("admission").get<std::string>(); const auto decoded=update::development::decode_confirmation_response(raw);
            need(decoded && decoded->method==update::development::ConfirmationMethod::inspect && decoded->observation && decoded->observation->phase==update::BackendPhase::trial &&
                update::development::encode_confirmation_response(*decoded)==raw && hs(decoded->observation->binding.boot)==match[1].str(),"inventory admission binding");
            add(0,1); continue;
        }
        if (std::regex_match(name,match,stage)) {
            const auto prefix="healthy-"+match[1].str()+'-';
            need(pending && files.contains(prefix+"intent.json") && !files.contains(prefix+"receipt.json") && !files.contains(prefix+"outcome.json") &&
                !files.contains("health-gc.json") && !files.contains("health-gc.next.json"),"inventory staging authority");
            const auto intent=record::parse(files.at(prefix+"intent.json"),record::Kind::intent);
            need(intent && intent->at("version")==4 && intent->at("operation")==match[1].str(),"inventory staging intent");
            const auto complete=Json::parse(bytes,nullptr,false);
            if (!complete.is_discarded()) {
                const auto outcome=record::parse(bytes,record::Kind::no_effect);
                need(outcome && record::same_no_effect(files.at(prefix+"intent.json"),*outcome),"inventory unknown complete staging");
            }
            pending(*intent); add(4,1); continue; // Owner proves same native images/boot/admission/preimage before recovery.
        }
        const bool healthy=std::regex_match(name,match,health);
        const auto kind=name.ends_with("-outcome.json") ? record::Kind::no_effect : name.ends_with("-intent.json") ? record::Kind::intent : record::Kind::receipt;
        const auto value=record::parse(bytes,kind); need(value.has_value(),"inventory record decode");
        if (healthy) { need(value->at("version")== (kind==record::Kind::no_effect ? 1 : 4) && value->at("operation")==match[1].str(),"inventory health binding"); }
        else { need(std::regex_match(name,match,legacy) && value->at("version")!=4 && value->at("operation")==match[2].str(),"inventory unknown filename"); }
        add(kind==record::Kind::intent ? 1U : kind==record::Kind::receipt ? 2U : 4U,value->at("version").get<unsigned>());
    }
    out.entries=files.size(); out.sha256=record::sha(digest.dump()); return out;
}
inline Snapshot capture(int directory,int lease,const Pending& pending={},unsigned uid=0,unsigned gid=0) {
    const auto root=source::stat(directory), held=source::stat(lease); struct stat named{};
    need(S_ISDIR(root.st_mode) && root.st_uid==uid && root.st_gid==gid && (root.st_mode&07777)==0700 &&
        !::fstatat(directory,"owner.lock",&named,AT_SYMLINK_NOFOLLOW) && source::same(held,named) && S_ISREG(held.st_mode) &&
        held.st_uid==uid && held.st_gid==gid && held.st_nlink==1 && (held.st_mode&07777)==0600 && !::flock(lease,LOCK_EX|LOCK_NB),"inventory owner lease");
    const int scan=::openat(directory,".",O_RDONLY|O_DIRECTORY|O_CLOEXEC); need(scan>=0,"inventory directory");
    struct Close { void operator()(DIR* dir) const { (void)::closedir(dir); } };
    std::unique_ptr<DIR,Close> entries(::fdopendir(scan)); if (!entries) { (void)::close(scan); need(false,"inventory directory stream"); }
    Files files;
    for (;;) {
        errno=0; const auto* entry=::readdir(entries.get()); if (!entry) { need(errno==0,"inventory directory read"); break; }
        const std::string name(entry->d_name); if (name=="." || name=="..") { continue; }
        need(files.size()<256 && name.size()<=128 && name.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-.")==name.npos,"inventory bounded filename");
        const auto file=source::open_file(directory,name.c_str()); const auto before=source::stat(file.get());
        need(S_ISREG(before.st_mode) && before.st_uid==uid && before.st_gid==gid && before.st_nlink==1 && (before.st_mode&07777)==0600 &&
            before.st_size>=0 && before.st_size<=4096,"inventory protected file");
        std::string bytes(static_cast<std::size_t>(before.st_size),'\0');
        need(source::read_at(file.get(),0,{reinterpret_cast<unsigned char*>(bytes.data()),bytes.size()}) && source::same(before,source::stat(file.get())) &&
            !::fstatat(directory,name.c_str(),&named,AT_SYMLINK_NOFOLLOW) && source::same(before,named),"inventory file changed");
        need(files.emplace(name,std::move(bytes)).second,"inventory duplicate filename");
    }
    return classify(files,pending);
}
} // namespace sbk::edge::root_reader_inventory
