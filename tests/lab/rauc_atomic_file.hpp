#pragma once

#include "boot_effect_support.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>

namespace sbk::edge::rauc_atomic_file {
using boot_effect_lab::Fd;
using boot_effect_lab::need;
inline constexpr std::size_t max_bytes = 4096, max_leaf_bytes = 128;
enum class Step { opened, body_started, written, file_synced, linked, directory_synced };
using Cut = std::function<void(Step)>;

inline void bounds(const std::string& leaf,std::string_view bytes) {
    need(!leaf.empty() && leaf.size() <= max_leaf_bytes && leaf != "." && leaf != ".." &&
         leaf.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-.") == leaf.npos &&
         !bytes.empty() && bytes.size() <= max_bytes,"atomic private file bounds");
}
inline struct stat directory_identity(int directory,unsigned uid,unsigned gid) {
    struct stat root{};
    need(!::fstat(directory,&root) && S_ISDIR(root.st_mode) && root.st_uid==uid && root.st_gid==gid &&
         !(root.st_mode&0022) && root.st_nlink>0,"atomic private directory");
    return root;
}

// Caller serializes publication. The directory is already anchored by an
// authenticated owner; uid/gid overrides exist only for unprivileged fixtures.
// No named partial file exists, including on filesystems without O_TMPFILE.
inline void publish(int directory, const std::string& leaf, std::string_view bytes,
                    unsigned uid = 0, unsigned gid = 0, const Cut& cut = {}) {
    bounds(leaf,bytes);
    const auto root=directory_identity(directory,uid,gid);
    const auto point = [&](Step step) { if (cut) { cut(step); } };
    const Fd file(::openat(directory, ".", O_TMPFILE | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600));
    need(file.get() >= 0 && !::fchmod(file.get(), 0600), "atomic private anonymous create");
    struct stat anonymous{};
    need(!::fstat(file.get(), &anonymous) && S_ISREG(anonymous.st_mode) && anonymous.st_uid == uid && anonymous.st_gid == gid &&
         anonymous.st_dev == root.st_dev && anonymous.st_nlink == 0 && anonymous.st_size == 0 &&
         (anonymous.st_mode & 07777) == 0600, "atomic private anonymous identity");
    point(Step::opened);
    if (cut) {
        // Exercise an actual partial body in fault tests. The ordinary path
        // makes one write_all call and does not add an extra syscall.
        const auto first = std::max<std::size_t>(1, bytes.size() / 2);
        boot_effect_lab::write_all(file.get(), bytes.substr(0, first));
        point(Step::body_started);
        boot_effect_lab::write_all(file.get(), bytes.substr(first));
    } else { boot_effect_lab::write_all(file.get(), bytes); }
    point(Step::written);
    need(!::fstat(file.get(), &anonymous) && anonymous.st_nlink == 0 &&
         anonymous.st_size >= 0 && static_cast<std::uint64_t>(anonymous.st_size) == bytes.size() &&
         !::fsync(file.get()), "atomic private file sync");
    point(Step::file_synced);
    struct stat current{};
    need(!::fstat(directory, &current) && current.st_dev == root.st_dev && current.st_ino == root.st_ino &&
         current.st_uid == uid && current.st_gid == gid && !(current.st_mode & 0022) && current.st_nlink > 0,
         "atomic private directory changed");
    // AT_EMPTY_PATH refers to this owned anonymous inode, never caller path
    // text or a /proc magic link. An existing target is never replaced.
    need(!::linkat(file.get(), "", directory, leaf.c_str(), AT_EMPTY_PATH), "atomic private no-replace link");
    point(Step::linked);
    need(!::fsync(directory), "atomic private directory sync");
    point(Step::directory_synced);
}

// Resume after a same-boot interruption following link but before directory
// sync. Validate exact bytes and protection before making that record durable.
inline void synchronize(int directory,const std::string& leaf,std::string_view expected,unsigned uid=0,unsigned gid=0) {
    bounds(leaf,expected); (void)directory_identity(directory,uid,gid);
    const Fd file(::openat(directory,leaf.c_str(),O_RDONLY|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK));
    struct stat before{},after{},named{};
    need(file.get()>=0 && !::fstat(file.get(),&before) && S_ISREG(before.st_mode) && before.st_uid==uid && before.st_gid==gid &&
         before.st_nlink==1 && (before.st_mode&07777)==0600 && before.st_size>=0 &&
         static_cast<std::uint64_t>(before.st_size)==expected.size(),"atomic private existing identity");
    std::array<char,max_bytes> bytes{}; std::size_t offset{};
    while (offset<expected.size()) {
        const auto count=::pread(file.get(),bytes.data()+offset,expected.size()-offset,static_cast<off_t>(offset));
        if (count<0 && errno==EINTR) { continue; }
        need(count>0,"atomic private existing read"); offset+=static_cast<std::size_t>(count);
    }
    need(std::string_view(bytes.data(),expected.size())==expected && !::fstat(file.get(),&after) &&
         before.st_dev==after.st_dev && before.st_ino==after.st_ino && before.st_size==after.st_size && before.st_mode==after.st_mode &&
         before.st_uid==after.st_uid && before.st_gid==after.st_gid && before.st_nlink==after.st_nlink &&
         before.st_mtim.tv_sec==after.st_mtim.tv_sec && before.st_mtim.tv_nsec==after.st_mtim.tv_nsec &&
         before.st_ctim.tv_sec==after.st_ctim.tv_sec && before.st_ctim.tv_nsec==after.st_ctim.tv_nsec &&
         !::fstatat(directory,leaf.c_str(),&named,AT_SYMLINK_NOFOLLOW) && named.st_dev==before.st_dev && named.st_ino==before.st_ino &&
         !::fsync(file.get()) && !::fsync(directory),"atomic private existing durability");
}
}  // namespace sbk::edge::rauc_atomic_file
