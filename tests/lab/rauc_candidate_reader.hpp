#pragma once
#include "rauc_candidate_reader_wire.hpp"
#include "rauc_reader_inventory.hpp"
#include "rauc_image_manifest.hpp"
#include "rauc_install_support.hpp"
#include <sbk_edge/update/release_manifest.hpp>
#include <linux/loop.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/sysmacros.h>
#include <system_error>

namespace sbk::edge::candidate_reader_lab {
namespace wire=candidate_reader_wire;
namespace source=root_reader_source;
namespace r=root_journal_readers;
namespace record=boot_effect_record;
namespace slot=rauc_install_support;
namespace inventory=root_reader_inventory;
using namespace boot_effect_lab;
inline std::string expected_image(const Json& policy,const std::string& which) {
    if (policy.at("version")==4) {
        need(which=="valid","candidate generation policy selector");
        return policy.at("image_sha256").get<std::string>();
    }
    need(policy.at("version")==3 && wire::selector(which),"candidate policy selector");
    return policy.at("reader_denials").contains(which) ? policy.at("reader_denials").at(which).get<std::string>() : policy.at("image_sha256").get<std::string>();
}
inline bool matches_generation(const Json& scope,const Json& policy,const slot::SlotRoles& slots,const inventory::Snapshot& captured) {
    return captured.install && captured.install->guarded && captured.entries<=rauc_install_journal::max_native_install_entries &&
        scope.at("job")==policy.at("job") && scope.at("release_sha256")==policy.at("release_sha256") &&
        scope.at("source_slot")==slots.source().name && scope.at("target_slot")==slots.target().name &&
        scope.at("inventory_sha256")==captured.sha256 &&
        static_cast<std::uint64_t>(record::integer(scope.at("generation"),std::numeric_limits<std::uint32_t>::max()))==
            static_cast<std::uint64_t>(captured.latest_generation)+1U;
}
inline bool release_bound(int bundle_root,const std::string& expected) {
    const auto file=source::open_file(bundle_root,"sbk-release.json");
    const auto stamp=source::stat(file.get());
    source::protected_file(stamp,0,0,update::release_manifest_max_bytes,false);
    return source::hash_file(file.get(),static_cast<std::uint64_t>(stamp.st_size))==expected &&
        source::same(stamp,source::stat(file.get()));
}
inline std::string mapping_attribute(const std::filesystem::path& path) {
    Fd fd(::open(path.c_str(),O_RDONLY|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK));
    if (fd.get()<0) { throw std::system_error(errno,std::generic_category(),"candidate mapping open "+path.string()); }
    std::array<char,513> buffer{}; std::string result; unsigned interrupts{};
    for (;;) {
        const auto count=::read(fd.get(),buffer.data(),buffer.size());
        if (count<0 && errno==EINTR && ++interrupts<=32) { continue; }
        if (count<0) { throw std::system_error(errno,std::generic_category(),"candidate mapping read "+path.string()); }
        if (!count) { return result; }
        need(static_cast<std::size_t>(count)<=512-result.size(),"candidate mapping attribute cap");
        result.append(buffer.data(),static_cast<std::size_t>(count));
    }
}
inline std::set<std::string> mapping_scan(const std::filesystem::path& root) {
    std::set<std::string> result;
    for (const auto& entry:std::filesystem::directory_iterator(root)) {
        const auto name=entry.path().filename().string();
        if (name.starts_with("loop") && std::filesystem::exists(entry.path()/"loop/backing_file")) {
            const auto backing=mapping_attribute(entry.path()/"loop/backing_file");
            if (!backing.empty()) { result.insert(name+':'+backing); } // An unbound loop has no backing file.
        } else if (name.starts_with("dm-") && std::filesystem::exists(entry.path()/"dm/name")) {
            const auto value=mapping_attribute(entry.path()/"dm/name"); need(!value.empty(),"candidate empty DM name"); result.insert(name+':'+value);
        }
        need(result.size()<=64,"candidate active mapping cap");
    }
    return result;
}
template<class Scan>
std::set<std::string> stable_mappings(Scan scan,std::chrono::milliseconds allowance=5000ms) {
    need(allowance>0ms && allowance<=5000ms,"candidate mapping budget");
    const auto deadline=std::chrono::steady_clock::now()+allowance;
    std::optional<std::set<std::string>> previous;
    std::string last="candidate mapping snapshot did not settle";
    for (;;) {
        need(std::chrono::steady_clock::now()<deadline,last.c_str());
        try {
            auto current=scan(); need(std::chrono::steady_clock::now()<deadline,last.c_str());
            if (previous && current==*previous) { return current; } previous=std::move(current);
        } catch (const std::system_error& error) {
            const auto code=error.code().value();
            if (code!=ENOENT && code!=ENODEV && code!=ENXIO && code!=EINVAL && code!=EIO) { throw; }
            previous.reset(); last=error.what();
        }
        need(std::chrono::steady_clock::now()<deadline,last.c_str()); std::this_thread::sleep_for(5ms);
    }
}
inline std::set<std::string> mappings() { return stable_mappings([] { return mapping_scan("/sys/class/block"); }); }
template<class Scan>
void wait_for_baseline(Scan scan,const std::set<std::string>& baseline,std::chrono::milliseconds allowance=5000ms) {
    need(allowance>0ms && allowance<=5000ms,"candidate baseline budget");
    const auto deadline=std::chrono::steady_clock::now()+allowance;
    for (;;) {
        const auto remaining=std::chrono::duration_cast<std::chrono::milliseconds>(deadline-std::chrono::steady_clock::now());
        need(remaining>0ms,"candidate mappings not restored");
        const auto current=scan(remaining);
        need(std::chrono::steady_clock::now()<deadline,"candidate mappings settled after deadline");
        if (current==baseline) { return; }
        std::this_thread::sleep_for(10ms);
    }
}
class ReadonlyImage {
public:
    ReadonlyImage(int bundle_root,std::uint64_t size) : image_(source::open_file(bundle_root,"rootfs.ext4")) {
        rauc_effect_peer::lab_image(); const auto info=source::stat(image_.get()); source::protected_file(info,0,0,256*1024*1024,false);
        need(static_cast<std::uint64_t>(info.st_size)==size,"candidate rootfs file size");
        if (::mknod("/dev/loop-control",S_IFCHR|0600,::makedev(10,237))) { need(errno==EEXIST,"candidate loop control node"); }
        Fd control(::open("/dev/loop-control",O_RDWR|O_CLOEXEC|O_NOFOLLOW)); const auto control_info=source::stat(control.get());
        need(S_ISCHR(control_info.st_mode) && control_info.st_rdev==::makedev(10,237),"candidate loop control identity");
        const auto number=::ioctl(control.get(),LOOP_CTL_GET_FREE); need(number>=0 && number<256,"candidate free loop");
        path_="/dev/loop"+std::to_string(number);
        if (::mknod(path_.c_str(),S_IFBLK|0600,::makedev(7,static_cast<unsigned>(number)))) { need(errno==EEXIST,"candidate loop node"); }
        loop_=Fd(::open(path_.c_str(),O_RDWR|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK)); const auto loop_info=source::stat(loop_.get());
        need(S_ISBLK(loop_info.st_mode) && loop_info.st_rdev==::makedev(7,static_cast<unsigned>(number)),"candidate loop identity");
        loop_config config{}; config.fd=static_cast<std::uint32_t>(image_.get()); config.block_size=4096;
        config.info.lo_flags=LO_FLAGS_READ_ONLY|LO_FLAGS_AUTOCLEAR; config.info.lo_sizelimit=size;
        need(!::ioctl(loop_.get(),LOOP_CONFIGURE,&config),"candidate readonly loop configure");
        loop_info64 actual{}; int readonly{};
        need(!::ioctl(loop_.get(),LOOP_GET_STATUS64,&actual) && !::ioctl(loop_.get(),BLKROGET,&readonly) && readonly==1 &&
            (actual.lo_flags&(LO_FLAGS_READ_ONLY|LO_FLAGS_AUTOCLEAR))==(LO_FLAGS_READ_ONLY|LO_FLAGS_AUTOCLEAR) &&
            actual.lo_inode==info.st_ino && actual.lo_device==info.st_dev,"candidate readonly backing binding");
    }
    Fd root() const { return source::readonly_block(path_.c_str(),loop_.get()); }
    std::string sha(std::uint64_t size) const { return rauc_install_support::device_hash(path_.c_str(),size); }
private:
    Fd image_,loop_; std::string path_;
};
inline void verify_image_files(int directory,const Json& policy) {
    const auto manifest_fd=source::open_file(directory,"etc/sbk-image-integrity.json"); const auto info=source::stat(manifest_fd.get()); source::protected_file(info,0,0,8192,false);
    std::string bytes(static_cast<std::size_t>(info.st_size),'\0'); need(source::read_at(manifest_fd.get(),0,{reinterpret_cast<unsigned char*>(bytes.data()),bytes.size()}),"candidate manifest read");
    const auto image=rauc_image_lab::manifest(bytes); need(image && image->at("layout")==policy.at("layout") &&
        image->at("kernel").at("sha256")==policy.at("kernel_sha256") && image->at("kernel").at("release")==policy.at("kernel_release"),"candidate actual kernel/layout declaration");
    const auto verify=[&](const Json& item,bool executable,std::uint64_t maximum) {
        const auto path=item.at("path").get<std::string>(); const auto file=source::open_file(directory,path.c_str()); const auto stamp=source::stat(file.get());
        source::protected_file(stamp,0,0,maximum,executable);
        need(item.at("bytes")==stamp.st_size && item.at("sha256")==source::hash_file(file.get(),static_cast<std::uint64_t>(stamp.st_size)),"candidate actual file hash");
    };
    verify(image->at("kernel"),false,96*1024*1024);
    for (const auto& app:image->at("applications")) { verify(app,true,32*1024*1024); }
}
inline std::string mount_point(const std::string& prefix) {
    std::string found;
    for (const auto& entry:std::filesystem::directory_iterator(prefix)) {
        const auto name=entry.path().filename().string(); need(name=="bundle" && entry.is_directory() && !entry.is_symlink() && found.empty(),"candidate single RAUC mount"); found=entry.path().string();
    }
    return found;
}
inline void cleanup_mount(const std::string& prefix,const std::set<std::string>& baseline) {
    const auto mounted=mount_point(prefix);
    if (!mounted.empty()) { need(!::umount2(mounted.c_str(),0) && !::rmdir(mounted.c_str()),"candidate normal bundle unmount"); }
    wait_for_baseline([](std::chrono::milliseconds remaining) {
        return stable_mappings([] { return mapping_scan("/sys/class/block"); },remaining);
    },baseline);
    need(!::rmdir(prefix.c_str()),"candidate mount prefix cleanup");
}
template<class MountRunner>
inline void inspect(const std::string& operation,const std::string& which,MountRunner&& mount_runner,
        std::function<std::shared_ptr<rauc_record_publication::Publisher>(int,int)> read_history={},
        bool require_health_window=false,bool require_abandonment=false) {
    rauc_effect_peer::lab_image(); Clock clock; const auto q=wire::read_request(6);
    const bool generation=wire::scoped(q);
    const bool fixed_health=bool(read_history);
    need(!fixed_health||generation,"fixed-health candidate requires generation scope");
    need((!require_health_window&&!require_abandonment)||fixed_health,"candidate requires protected job scope");
    need(q.at("operation")==operation && q.at("selector")==which,"candidate launcher scope"); wire::live(q,clock);
    const auto raw_policy=read_file("/etc/sbk-install-policy.json",4096); const auto policy=rauc_install_lab::policy(raw_policy);
    need(policy && policy->at("version")== (generation ? 4 : 3) && q.at("policy_sha256")==record::sha(raw_policy) &&
        q.at("boot")==read_file("/proc/sys/kernel/random/boot_id",64).substr(0,36) &&
        rauc_install_lab::expected_bundle(*policy,which)==q.at("bundle_sha256"),"candidate protected policy/artifact");
    const auto boot_policy=sbk::edge::boot_lab::load_policy("/etc/sbk-boot-source.json");
    const auto native=platform::linux::capture_linux_nor_boot(boot_policy,window(clock));
    need(native.boot!=nullptr,"candidate native boot source");
    const auto slots=slot::roles(native.boot->facts().current_bootname);
    need(slots.has_value(),"candidate actual slot selection");
    if (generation) {
        need(slot::matches_root(native.boot->facts(),boot_policy,*slots,slot::identity(slots->source()),slot::identity(slots->target())),
             "candidate source and target devices");
    } else {
        need(slots->running==slot::Slot::a && read_file("/sys/class/block/vdb/ro",16)=="1\n","candidate actual readonly current A");
    }
    Fd journal(::open("/state/nor-guard",O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC));
    const auto format_set=generation ? inventory::FormatSet::fallback_install : inventory::FormatSet::legacy;
    const auto read_inventory=[&] {
        const auto history=read_history?read_history(journal.get(),8):nullptr;
        wire::live(q,clock);
        return inventory::capture(journal.get(),8,{},0,0,format_set,history.get());
    };
    const auto before_inventory=read_inventory();
    if (generation) { need(matches_generation(q.at("transaction"),*policy,*slots,before_inventory),"candidate generation inventory scope"); }
    Fd payload(::open("/bundle",O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC)); const auto name=which+".raucb";
    const auto bundle=source::open_file(payload.get(),name.c_str()); const auto bundle_info=source::stat(bundle.get()); source::protected_file(bundle_info,0,0,256*1024*1024,false);
    struct statvfs flags{}; need(!::fstatvfs(payload.get(),&flags) && (flags.f_flag&ST_RDONLY) && q.at("bundle_bytes")==bundle_info.st_size &&
        q.at("bundle_sha256")==source::hash_file(bundle.get(),static_cast<std::uint64_t>(bundle_info.st_size)),"candidate readonly exact bundle");
    const auto expected=expected_image(*policy,which); const auto baseline=mappings();
    const auto prefix=rauc_effect_peer::directory(operation)+"/reader-"+which; need(!::mkdir(prefix.c_str(),0700),"candidate mount prefix");
    Json proof{{"format","sbk.edge.qemu.candidate-reader-result"},{"version",q.at("version")},{"operation",operation},{"selector",which},{"boot",q.at("boot")},
        {"reader_pid",::getpid()},{"request_sha256",record::sha(q.dump())},{"active_sha256",q.at("active_sha256")},{"bundle_sha256",q.at("bundle_sha256")},
        {"expected_image_sha256",expected},{"image_sha256",nullptr},{"decision","denied"},{"stage","bundle"},{"signature_verified",false},{"image_verified",false},
        {"metadata_bound",false},{"inventory_sha256",nullptr},{"current_helper_sha256",nullptr},{"candidate_helper_sha256",nullptr},{"current_note_sha256",nullptr},
        {"candidate_note_sha256",nullptr},{"namespace_private",true},{"mappings_restored",true},{"candidate_executed",false},{"sampled_monotonic_ms",0},
        {"assessment","not_evaluated"},{"actual_writers_declared",nullptr}};
    if (generation) {
        proof["transaction"]=q.at("transaction");
        proof["current_install_note_sha256"]=nullptr;
        proof["candidate_install_note_sha256"]=nullptr;
    }
    std::exception_ptr infrastructure;
    bool setup=true;
    try {
        const auto mounted_status=mount_runner();
        setup=false;
        if (mounted_status==0) {
            proof["signature_verified"]=true; proof["stage"]="image";
            setup=true;
            const auto point=mount_point(prefix); need(!point.empty(),"candidate mounted bundle absent");
            Fd mounted(::open(point.c_str(),O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC)); mount_attr attrs{};
            attrs.attr_set=MOUNT_ATTR_RDONLY|MOUNT_ATTR_NOSUID|MOUNT_ATTR_NODEV|MOUNT_ATTR_NOEXEC;
            need(mounted.get()>=0 && !::syscall(SYS_mount_setattr,mounted.get(),"",AT_EMPTY_PATH,&attrs,sizeof(attrs)),"candidate readonly bundle mount attributes");
            {
                ReadonlyImage image(mounted.get(),policy->at("image_bytes").get<std::uint64_t>());
                setup=false;
                need(image.sha(policy->at("image_bytes").get<std::uint64_t>())==expected,"candidate full signed image digest");
                if (generation) {
                    need(release_bound(mounted.get(),policy->at("release_sha256").get<std::string>()),"candidate signed release digest");
                }
                auto candidate=image.root(); verify_image_files(candidate.get(),*policy); proof["image_verified"]=true; proof["image_sha256"]=expected; proof["stage"]="reader";
                auto current=source::readonly_slot(slots->current_index()); source::FileView a(current.get(),0,0), b(candidate.get(),0,0); proof["metadata_bound"]=true;
                if(fixed_health){
                    need(a.fixed_health_supported()&&b.fixed_health_supported(),"fixed-health candidate reader floor");
                    need(!before_inventory.checkpoint_sha256||
                        (a.lineage_checkpoint_supported(before_inventory.checkpoint_version)&&
                         b.lineage_checkpoint_supported(before_inventory.checkpoint_version)),"checkpoint candidate reader floor");
                    const bool registry_v3=require_abandonment||(before_inventory.checkpoint_version==2&&before_inventory.checkpoint_generation>0);
                    need(!require_abandonment||(a.branch_abandonment_supported()&&b.branch_abandonment_supported()),
                        "B8 candidate and fallback Root reader floor");
                    const source::ConfigBranchManagerFile current_reader(current.get(),0,0,183,registry_v3,require_abandonment),
                        candidate_reader(candidate.get(),0,0,183,registry_v3,require_abandonment);
                    current_reader.check();candidate_reader.check();
                }
                proof["current_helper_sha256"]=a.metadata().at("helper").at("sha256"); proof["candidate_helper_sha256"]=b.metadata().at("helper").at("sha256");
                proof["current_note_sha256"]=a.metadata().at("note_sha256"); proof["candidate_note_sha256"]=b.metadata().at("note_sha256"); proof["stage"]="inventory";
                if (generation) {
                    if (a.install_note_sha256()) { proof["current_install_note_sha256"]=*a.install_note_sha256(); }
                    if (b.install_note_sha256()) { proof["candidate_install_note_sha256"]=*b.install_note_sha256(); }
                }
                const auto measured=read_inventory(); need(measured.sha256==before_inventory.sha256,"candidate reader mutated journal");
                proof["inventory_sha256"]=measured.sha256; proof["stage"]="policy";
                const std::array<std::optional<r::Support>,3> readers{b.support(),a.support(),a.support()};
                const std::array<r::WriteRequirement,1> install{{{r::FormatId::install_receipt,{2,2}}}};
                const auto assessed=r::assess(readers,measured.facts);
                const bool generation_ready=!generation || r::permits_install_generation(a.install_support(),b.install_support(),measured.install);
                const bool window_ready=(!require_health_window&&!before_inventory.health_checkpoint_sha256) ||
                    (a.health_window_supported() && b.health_window_supported());
                const bool writers=generation_ready && window_ready && (generation || r::permits_writes(a.support(),install)) && r::permits_writes(a.support(),r::activation_writes) &&
                    r::permits_writes(a.support(),r::native_health_writes) && r::permits_writes(b.support(),r::native_health_writes);
                proof["assessment"]=!generation_ready || !window_ready || assessed.decision==r::Decision::incompatible ? "incompatible" :
                    assessed.decision==r::Decision::compatible ? "compatible" : "unknown";
                proof["actual_writers_declared"]=writers;
                need(assessed.decision==r::Decision::compatible && writers,"candidate actual reader/writer floor");
                a.check(); b.check(); wire::live(q,clock); proof["decision"]="compatible"; proof["stage"]="accepted";
            }
        }
    } catch (const std::exception&) {
        // Only semantic stages become denied observations; setup/cleanup or
        // transport errors still fail the child and cannot count as a denial.
        proof["decision"]="denied";
        if (setup) { infrastructure=std::current_exception(); }
    }
    cleanup_mount(prefix,baseline);
    if (infrastructure) { std::rethrow_exception(infrastructure); }
    need(read_inventory().sha256==before_inventory.sha256,"candidate final journal changed");
    wire::live(q,clock); const auto now=clock.now(); need(now.has_value(),"candidate completion clock"); proof["sampled_monotonic_ms"]=now->monotonic_ms;
    wire::result(proof,q,::getpid(),expected); wire::write_reply(7,proof);
}
} // namespace sbk::edge::candidate_reader_lab
