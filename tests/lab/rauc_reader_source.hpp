#pragma once
#include "rauc_journal_readers.hpp"
#include "boot_effect_support.hpp"
#include "rauc_effect_peer.hpp"
#include <linux/mount.h>
#include <linux/openat2.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace sbk::edge::root_reader_source {
namespace r = root_journal_readers;
namespace record = boot_effect_record;
using namespace boot_effect_lab;
inline constexpr const char* metadata_path = "etc/sbk-root-reader.json";
inline constexpr const char* helper_path = "bin/rauc-health-owner-lab";
inline constexpr std::uint64_t helper_limit = 32 * 1024 * 1024;
inline bool same(const struct stat& a,const struct stat& b) {
    return a.st_dev==b.st_dev && a.st_ino==b.st_ino && a.st_mode==b.st_mode && a.st_uid==b.st_uid && a.st_gid==b.st_gid &&
        a.st_nlink==b.st_nlink && a.st_size==b.st_size && a.st_mtim.tv_sec==b.st_mtim.tv_sec && a.st_mtim.tv_nsec==b.st_mtim.tv_nsec &&
        a.st_ctim.tv_sec==b.st_ctim.tv_sec && a.st_ctim.tv_nsec==b.st_ctim.tv_nsec;
}
inline struct stat stat(int fd) { struct stat value{}; need(fd>=0 && !::fstat(fd,&value),"reader file stat"); return value; }
inline Fd open_file(int directory,const char* relative) {
    open_how how{}; how.flags=O_RDONLY|O_CLOEXEC|O_NONBLOCK;
    how.resolve=RESOLVE_BENEATH|RESOLVE_NO_SYMLINKS|RESOLVE_NO_MAGICLINKS|RESOLVE_NO_XDEV;
    Fd file(static_cast<int>(::syscall(SYS_openat2,directory,relative,&how,sizeof(how)))); need(file.get()>=0,"reader protected path"); return file;
}
inline void protected_file(const struct stat& info,unsigned uid,unsigned gid,std::uint64_t maximum,bool executable) {
    need(S_ISREG(info.st_mode) && info.st_uid==uid && info.st_gid==gid && info.st_nlink==1 && !(info.st_mode&06022) &&
        info.st_size>0 && static_cast<std::uint64_t>(info.st_size)<=maximum && ((info.st_mode&0111)!=0)==executable,"reader file protection");
}
inline bool read_at(int fd,std::uint64_t offset,std::span<unsigned char> output) {
    std::size_t done{}; unsigned retries{};
    while (done<output.size()) {
        const auto count=::pread(fd,output.data()+done,output.size()-done,static_cast<off_t>(offset+done));
        if (count<0 && errno==EINTR && ++retries<=32) { continue; }
        if (count<=0) { return false; } done+=static_cast<std::size_t>(count);
    }
    return true;
}
inline std::string hash_file(int fd,std::uint64_t size) {
    std::unique_ptr<EVP_MD_CTX,decltype(&EVP_MD_CTX_free)> context(EVP_MD_CTX_new(),EVP_MD_CTX_free);
    need(context && EVP_DigestInit_ex(context.get(),EVP_sha256(),nullptr)==1,"reader hash init");
    std::array<unsigned char,65536> bytes{}; std::uint64_t done{};
    while (done<size) {
        const auto count=static_cast<std::size_t>(std::min<std::uint64_t>(bytes.size(),size-done));
        need(read_at(fd,done,std::span<unsigned char>(bytes).first(count)) && EVP_DigestUpdate(context.get(),bytes.data(),count)==1,"reader hash read"); done+=count;
    }
    std::array<unsigned char,32> digest{}; unsigned count{};
    need(EVP_DigestFinal_ex(context.get(),digest.data(),&count)==1 && count==digest.size(),"reader hash final"); return hs(digest);
}
inline Json json(std::string_view bytes) {
    need(!bytes.empty() && bytes.size()<=8192 && bytes.find('\0')==bytes.npos,"reader metadata size");
    std::vector<std::set<std::string>> keys; unsigned events{};
    return Json::parse(bytes,[&](int depth,Json::parse_event_t event,Json& item) {
        need(depth<=6 && ++events<=384,"reader metadata complexity");
        if (event==Json::parse_event_t::object_start) { keys.emplace_back(); }
        else if (event==Json::parse_event_t::key) { need(!keys.empty() && keys.back().insert(item.get<std::string>()).second,"reader metadata duplicate"); }
        else if (event==Json::parse_event_t::object_end) { keys.pop_back(); }
        return true;
    });
}
inline r::Support artifact(const Json& value) {
    record::exact(value,{"format","version","helper","note_sha256","support"});
    need(value.at("format")=="sbk.edge.qemu.root-reader-artifact" && record::integer(value.at("version"),1)==1,"reader artifact version");
    const auto& helper=value.at("helper"); record::exact(helper,{"path","bytes","sha256"});
    need(helper.at("path")==helper_path && record::integer(helper.at("bytes"),helper_limit)>=64 &&
        record::hex(helper.at("sha256").get<std::string>(),64) && record::hex(value.at("note_sha256").get<std::string>(),64),"reader artifact binding");
    auto support=r::parse(value.at("support").dump()); need(support.has_value(),"reader artifact declaration"); return *support;
}
class FileView {
public:
    // Content/file boundary only. Actual SlotPair supplies literal Root identity
    // and a detached readonly anchor after NativeSource full image verification.
    FileView(int directory,unsigned uid,unsigned gid,unsigned machine=183)
        : root_(::fcntl(directory,F_DUPFD_CLOEXEC,3)), metadata_(open_file(root_.get(),metadata_path)), helper_(open_file(root_.get(),helper_path)),
          metadata_stamp_(stat(metadata_.get())), helper_stamp_(stat(helper_.get())) {
        protected_file(metadata_stamp_,uid,gid,8192,false); protected_file(helper_stamp_,uid,gid,helper_limit,true);
        std::string body(static_cast<std::size_t>(metadata_stamp_.st_size),'\0');
        need(read_at(metadata_.get(),0,{reinterpret_cast<unsigned char*>(body.data()),body.size()}),"reader metadata read");
        value_=json(body); support_=artifact(value_);
        const auto notes=r::elf_notes_read(static_cast<std::uint64_t>(helper_stamp_.st_size),[&](std::uint64_t at,std::span<unsigned char> bytes) { return read_at(helper_.get(),at,bytes); });
        std::array<unsigned char,20> header{}; need(read_at(helper_.get(),0,header),"reader ELF header");
        const auto arch=static_cast<unsigned>(header[18])|(static_cast<unsigned>(header[19])<<8U);
        need(arch==machine && notes && notes->base && record::sha(*notes->base)==value_.at("note_sha256").get<std::string>() &&
            Json::parse(*notes->base)==value_.at("support") && value_.at("helper").at("bytes")==helper_stamp_.st_size &&
            hash_file(helper_.get(),static_cast<std::uint64_t>(helper_stamp_.st_size))==value_.at("helper").at("sha256").get<std::string>(),"reader actual ELF/metadata mismatch");
        if (notes->install) {
            install_support_=r::parse_install(*notes->install);
            if (install_support_) { install_note_sha256_=record::sha(*notes->install); }
        }
        dispatch_capacity_supported_=notes->dispatch_capacity==r::dispatch_capacity_text;
        check();
    }
    void check() const {
        need(same(metadata_stamp_,stat(metadata_.get())) && same(helper_stamp_,stat(helper_.get())),"reader pinned file changed");
        const auto meta=open_file(root_.get(),metadata_path), helper=open_file(root_.get(),helper_path);
        need(same(metadata_stamp_,stat(meta.get())) && same(helper_stamp_,stat(helper.get())),"reader path changed");
    }
    const r::Support& support() const { return support_; }
    const std::optional<r::InstallSupport>& install_support() const { return install_support_; }
    const std::optional<std::string>& install_note_sha256() const { return install_note_sha256_; }
    bool dispatch_capacity_supported() const { return dispatch_capacity_supported_; }
    const Json& metadata() const { return value_; }
    int helper_fd() const { return helper_.get(); }
private:
    Fd root_,metadata_,helper_; struct stat metadata_stamp_{},helper_stamp_{}; Json value_; r::Support support_{};
    std::optional<r::InstallSupport> install_support_;
    std::optional<std::string> install_note_sha256_;
    bool dispatch_capacity_supported_{};
};
inline Fd readonly_block(const char* device,int backing) {
    rauc_effect_peer::lab_image(); need(::geteuid()==0,"reader mount LAB scope");
    const auto info=stat(backing); need(S_ISBLK(info.st_mode),"reader block source");
    Fd context(static_cast<int>(::syscall(SYS_fsopen,"ext4",FSOPEN_CLOEXEC))); need(context.get()>=0,"reader fsopen");
    need(!::syscall(SYS_fsconfig,context.get(),FSCONFIG_SET_STRING,"source",device,0) &&
        !::syscall(SYS_fsconfig,context.get(),FSCONFIG_SET_FLAG,"ro",nullptr,0) &&
        !::syscall(SYS_fsconfig,context.get(),FSCONFIG_SET_FLAG,"noload",nullptr,0) &&
        !::syscall(SYS_fsconfig,context.get(),FSCONFIG_CMD_CREATE,nullptr,nullptr,0),"reader readonly noload context");
    Fd mount(static_cast<int>(::syscall(SYS_fsmount,context.get(),FSMOUNT_CLOEXEC,MOUNT_ATTR_RDONLY|MOUNT_ATTR_NODEV|MOUNT_ATTR_NOSUID|MOUNT_ATTR_NOEXEC)));
    need(mount.get()>=0,"reader detached mount"); Fd root(::openat(mount.get(),".",O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC));
    struct statvfs flags{}; need(root.get()>=0 && !::fstatvfs(root.get(),&flags) && (flags.f_flag&(ST_RDONLY|ST_NODEV|ST_NOSUID|ST_NOEXEC))==(ST_RDONLY|ST_NODEV|ST_NOSUID|ST_NOEXEC) &&
        stat(root.get()).st_dev==info.st_rdev,"reader readonly mount identity"); return root;
}
inline Fd readonly_slot(std::size_t index) {
    rauc_effect_peer::lab_image(); need(::geteuid()==0 && index<2,"reader slot LAB scope");
    const char* device=index==0 ? "/dev/vdb" : "/dev/vdc"; Fd backing(::open(device,O_RDONLY|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK));
    return readonly_block(device,backing.get());
}
class SlotPair {
public:
    // NativeSource alone binds this file view to its full A/B image hashes.
    SlotPair(std::string current,const Json& installed, std::string candidate = "B")
        : current_(std::move(current)), candidate_(std::move(candidate)),
        roots_{readonly_slot(0),readonly_slot(1)}, files_{FileView(roots_[0].get(),0,0),FileView(roots_[1].get(),0,0)} {
        need(current_=="A" || current_=="B","reader current slot");
        need(candidate_=="A" || candidate_=="B","reader candidate slot");
        images_={installed.at("active_sha256").get<std::string>(),installed.at("candidate_sha256").get<std::string>()};
    }
    std::array<std::optional<r::Support>,3> supports() const {
        const std::size_t at=current_=="A" ? 0U : 1U;
        return {files_[candidate_=="A" ? 0U : 1U].support(),files_[at].support(),files_[1-at].support()};
    }
    void check() const {
        for (std::size_t i=0;i<files_.size();++i) {
            struct statvfs flags{}; need(!::fstatvfs(roots_[i].get(),&flags) && (flags.f_flag&ST_RDONLY),"reader mount lost readonly"); files_[i].check();
        }
    }
    int current_helper_fd() const { return files_[current_=="A" ? 0U : 1U].helper_fd(); }
    const r::Support& current_support() const { return files_[current_=="A" ? 0U : 1U].support(); }
    const r::Support& candidate_support() const { return files_[candidate_=="A" ? 0U : 1U].support(); }
    const std::optional<r::InstallSupport>& current_install_support() const { return files_[current_=="A" ? 0U : 1U].install_support(); }
    const std::optional<r::InstallSupport>& other_install_support() const { return files_[current_=="A" ? 1U : 0U].install_support(); }
    Json evidence() const {
        Json result=Json::array(); for (std::size_t i=0;i<files_.size();++i) { result.push_back(Json{{"slot",i==0 ? "A" : "B"},
            {"image_sha256",images_[i]},{"helper_sha256",files_[i].metadata().at("helper").at("sha256")},{"note_sha256",files_[i].metadata().at("note_sha256")}}); } return result;
    }
private:
    std::string current_, candidate_; std::array<Fd,2> roots_; std::array<FileView,2> files_; std::array<std::string,2> images_;
};
} // namespace sbk::edge::root_reader_source
