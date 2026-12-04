#pragma once
#include "boot_effect_recovery.hpp"
#include "rauc_install_policy.hpp"
#include "rauc_install_record.hpp"
#include <algorithm>
#include <array>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <linux/fs.h>
#include <linux/magic.h>
#include <sys/ioctl.h>
#include <sys/sysmacros.h>
#include <sys/vfs.h>

namespace sbk::edge::rauc_install_support {
using namespace sbk::edge::boot_effect_lab;
using rauc_install_record::Slot;

struct SlotEndpoint {
    const char* name;
    const char* device;
    const char* counter;
};
inline constexpr std::array<SlotEndpoint,2> endpoints{{
    {"A","/dev/vdb","BOOT_A_LEFT"}, {"B","/dev/vdc","BOOT_B_LEFT"}}};

struct SlotRoles {
    Slot running;
    std::size_t current_index() const { return running==Slot::a ? 0U : 1U; }
    const SlotEndpoint& source() const { return endpoints[current_index()]; }
    const SlotEndpoint& target() const { return endpoints[1U-current_index()]; }
};

inline std::optional<SlotRoles> roles(std::string_view bootname) {
    if (bootname=="A") { return SlotRoles{Slot::a}; }
    if (bootname=="B") { return SlotRoles{Slot::b}; }
    return {};
}

struct DeviceIdentity {
    unsigned major_number, minor_number;
    bool readonly;
    std::string serial;
};

inline bool matches_root(const platform::linux::LinuxBootFacts& boot, const platform::linux::NorBootPolicy& policy, const SlotRoles& slots,
                         const DeviceIdentity& source, const DeviceIdentity& target) {
    if (!rauc_install_record::valid_slot(slots.running) || boot.current_bootname!=slots.source().name ||
        source.major_number!=boot.root_major || source.minor_number!=boot.root_minor ||
        (target.major_number==source.major_number && target.minor_number==source.minor_number) ||
        !source.readonly || target.readonly || source.serial.empty() || source.serial!=boot.root_serial) { return false; }
    const auto expected=std::find_if(policy.slots.begin(),policy.slots.end(),[&](const auto& item) {
        return item.bootname==slots.target().name;
    });
    return expected!=policy.slots.end() && !target.serial.empty() && target.serial!=source.serial && target.serial==expected->serial;
}

inline std::string block_serial(unsigned major_number, unsigned minor_number) {
    const auto base="/sys/dev/block/"+std::to_string(major_number)+':'+std::to_string(minor_number);
    constexpr auto flags=O_RDONLY|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK;
    Fd fd(::open((base+"/serial").c_str(),flags));
    if (fd.get()<0 && errno==ENOENT) { fd=Fd(::open((base+"/device/serial").c_str(),flags)); }
    struct statfs filesystem{};
    need(fd.get()>=0 && !::fstatfs(fd.get(),&filesystem) && filesystem.f_type==SYSFS_MAGIC,"install serial sysfs");
    std::array<char,129> buffer{};
    ssize_t size{};
    do { size=::read(fd.get(),buffer.data(),buffer.size()); } while (size<0 && errno==EINTR);
    need(size>0 && static_cast<std::size_t>(size)<buffer.size(),"install serial bound");
    const std::string_view text(buffer.data(),static_cast<std::size_t>(size));
    const auto start=text.find_first_not_of(" \r\n\t"), end=text.find_last_not_of(" \r\n\t");
    need(start!=text.npos,"install serial value");
    return std::string(text.substr(start,end-start+1));
}

inline DeviceIdentity identity(const SlotEndpoint& endpoint) {
    const Fd device(::open(endpoint.device,O_RDONLY|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK));
    struct stat stamp{};
    int readonly{};
    need(device.get()>=0 && !::fstat(device.get(),&stamp) && S_ISBLK(stamp.st_mode) &&
         !::ioctl(device.get(),BLKROGET,&readonly) && (readonly==0 || readonly==1),"install slot identity");
    const auto major_number=::major(stamp.st_rdev), minor_number=::minor(stamp.st_rdev);
    return {major_number,minor_number,readonly==1,block_serial(major_number,minor_number)};
}

inline bool target_disabled(const Map& state, const SlotRoles& slots) {
    if (!rauc_install_record::valid_slot(slots.running)) { return false; }
    const auto order=state.find("BOOT_ORDER"), source=state.find(slots.source().counter), target=state.find(slots.target().counter);
    return order!=state.end() && order->second==std::string(slots.source().name)+' '+slots.target().name &&
        source!=state.end() && (source->second=="1" || source->second=="2" || source->second=="3") &&
        target!=state.end() && target->second=="0";
}

inline std::string rauc_slots(const SlotRoles& slots) {
    need(rauc_install_record::valid_slot(slots.running),"install valid slot roles");
    std::string config;
    for (std::size_t index=0;index<endpoints.size();++index) {
        const auto& slot=endpoints[index];
        config+="[slot.rootfs."+std::to_string(index)+"]\ndevice="+slot.device+"\ntype=ext4\nbootname="+slot.name+
            "\nreadonly="+(index==slots.current_index() ? "true\n" : "false\n");
    }
    return config;
}

inline std::string device_hash(const char* path, std::uint64_t expected_bytes = 64 * 1024 * 1024) {
    // Bypass filesystem buffer-cache metadata and avoid filling RAM with 64MiB
    // slot scans. Readback includes the mounted source.
    Fd source(::open(path, O_RDONLY | O_DIRECT | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK)); struct stat stamp{}; std::uint64_t bytes{};
    need((expected_bytes == 64 * 1024 * 1024 || expected_bytes == 256 * 1024 * 1024) && source.get() >= 0 && !::fstat(source.get(), &stamp) && S_ISBLK(stamp.st_mode) && !::ioctl(source.get(), BLKGETSIZE64, &bytes) && bytes == expected_bytes, "slot device size");
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> context(EVP_MD_CTX_new(), EVP_MD_CTX_free); need(context && EVP_DigestInit_ex(context.get(), EVP_sha256(), nullptr) == 1, "slot hash init");
    alignas(4096) std::array<char, 65536> buffer{}; std::uint64_t done{};
    while (done < bytes) { const auto count = ::read(source.get(), buffer.data(), buffer.size()); if (count < 0 && errno == EINTR) { continue; } need(count > 0 && done + static_cast<std::uint64_t>(count) <= bytes && EVP_DigestUpdate(context.get(), buffer.data(), static_cast<std::size_t>(count)) == 1, "slot hash read"); done += static_cast<std::uint64_t>(count); }
    std::array<unsigned char, 32> digest{}; unsigned size{}; need(EVP_DigestFinal_ex(context.get(), digest.data(), &size) == 1 && size == digest.size(), "slot hash final"); return hs(digest);
}
inline Json installed_receipt(int journal) {
    auto value = sbk::edge::rauc_install_lab::receipt(read_record_bytes(journal, "signed-install-receipt.json"));
    need(value.has_value(), "protected install receipt schema"); return std::move(*value);
}
}
